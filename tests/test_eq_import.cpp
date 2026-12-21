// UI-2: Equalizer APO / AutoEQ import and export.
#include <cmath>
#include <complex>
#include <numbers>
#include <string>

#include <doctest/doctest.h>

#include "res/config/eq_profile.hpp"

using namespace res::config;
using res::dsp::FilterType;

namespace {

// Independent reference: Equalizer APO's biquad as described in its configuration
// reference and the RBJ cookbook (Q, bandwidth in octaves, or shelf slope S; corner
// frequency shift for LS/HS without the C suffix).
std::complex<double> reference_response(const std::string& kind, double fs, double f0, double gain, double width,
                                        bool width_is_bw_or_s, bool corner, double f) {
    const double pi = std::numbers::pi;
    double A = std::pow(10.0, gain / 40.0);
    if (corner) {
        double s = width;
        if (!width_is_bw_or_s) s = 1.0 / ((1.0 / (width * width) - 2.0) / (A + 1.0 / A) + 1.0);
        const double factor = std::pow(10.0, std::abs(gain) / 80.0 / s);
        f0 = kind == "LS" ? f0 * factor : f0 / factor;
    }
    const double w0 = 2 * pi * f0 / fs, cw = std::cos(w0), sw = std::sin(w0);
    double alpha;
    if (!width_is_bw_or_s) alpha = sw / (2 * width);
    else if (kind == "LS" || kind == "HS") alpha = sw / 2 * std::sqrt((A + 1 / A) * (1 / width - 1) + 2);
    else alpha = sw * std::sinh(std::numbers::ln2 / 2 * width * w0 / sw);
    double b0, b1, b2, a0, a1, a2;
    const double beta = 2 * std::sqrt(A) * alpha;
    if (kind == "PK") { b0 = 1 + alpha * A; b1 = -2 * cw; b2 = 1 - alpha * A; a0 = 1 + alpha / A; a1 = -2 * cw; a2 = 1 - alpha / A; }
    else if (kind == "LP") { b0 = (1 - cw) / 2; b1 = 1 - cw; b2 = b0; a0 = 1 + alpha; a1 = -2 * cw; a2 = 1 - alpha; }
    else if (kind == "HP") { b0 = (1 + cw) / 2; b1 = -(1 + cw); b2 = b0; a0 = 1 + alpha; a1 = -2 * cw; a2 = 1 - alpha; }
    else if (kind == "BP") { b0 = alpha; b1 = 0; b2 = -alpha; a0 = 1 + alpha; a1 = -2 * cw; a2 = 1 - alpha; }
    else if (kind == "NO") { b0 = 1; b1 = -2 * cw; b2 = 1; a0 = 1 + alpha; a1 = -2 * cw; a2 = 1 - alpha; }
    else if (kind == "AP") { b0 = 1 - alpha; b1 = -2 * cw; b2 = 1 + alpha; a0 = 1 + alpha; a1 = -2 * cw; a2 = 1 - alpha; }
    else if (kind == "LS") {
        b0 = A * ((A + 1) - (A - 1) * cw + beta); b1 = 2 * A * ((A - 1) - (A + 1) * cw); b2 = A * ((A + 1) - (A - 1) * cw - beta);
        a0 = (A + 1) + (A - 1) * cw + beta; a1 = -2 * ((A - 1) + (A + 1) * cw); a2 = (A + 1) + (A - 1) * cw - beta;
    } else { // HS
        b0 = A * ((A + 1) + (A - 1) * cw + beta); b1 = -2 * A * ((A - 1) + (A + 1) * cw); b2 = A * ((A + 1) + (A - 1) * cw - beta);
        a0 = (A + 1) - (A - 1) * cw + beta; a1 = 2 * ((A - 1) - (A + 1) * cw); a2 = (A + 1) - (A - 1) * cw - beta;
    }
    const std::complex<double> z1 = std::polar(1.0, -2 * pi * f / fs), z2 = z1 * z1;
    return (b0 + b1 * z1 + b2 * z2) / (a0 + a1 * z1 + a2 * z2);
}

double max_error_db(const EqBand& band, const std::string& kind, double fs, double width, bool bw_or_s, bool corner) {
    const auto sections = res::dsp::design(to_filter_spec(band, fs), fs);
    double worst = 0;
    for (double f = 10; f < 0.45 * fs; f *= 1.05) {
        const auto ours = sections.response(2 * std::numbers::pi * f / fs);
        const auto ref = reference_response(kind, fs, band.freq_hz, band.gain_db, width, bw_or_s, corner, f);
        worst = std::max(worst, std::abs(20 * std::log10(std::abs(ours) / std::abs(ref))));
        worst = std::max(worst, std::abs(std::arg(ours / ref)) * 20.0); // phase, scaled so 0.001 rad ~ 0.02
    }
    return worst;
}

// Written for these tests in the AutoEQ "ParametricEQ.txt" style; values are made up.
const char* kAutoEqStyle =
    "Preamp: -6.4 dB\n"
    "Filter 1: ON LSC Fc 105 Hz Gain 5.8 dB Q 0.70\n"
    "Filter 2: ON PK Fc 180 Hz Gain -2.9 dB Q 0.55\n"
    "Filter 3: ON PK Fc 1450 Hz Gain 1.7 dB Q 1.90\n"
    "Filter 4: ON PK Fc 3200 Hz Gain -3.1 dB Q 3.40\n"
    "Filter 5: ON HSC Fc 10000 Hz Gain -4.0 dB Q 0.70\n";

} // namespace

TEST_CASE("AutoEQ-style file imports with every field") {
    const auto r = import_equalizer_apo(kAutoEqStyle);
    CHECK(r.warnings.empty());
    const auto& p = r.profile;
    CHECK(p.preamp_db == doctest::Approx(-6.4));
    REQUIRE(p.bands.size() == 5);
    CHECK(p.bands[0].type == FilterType::LowShelf);
    CHECK(p.bands[0].type_token == "LSC");
    CHECK(p.bands[0].width_kind == WidthKind::Q);
    CHECK(p.bands[0].width == doctest::Approx(0.70));
    CHECK_FALSE(p.bands[0].corner_freq);
    CHECK(p.bands[3].freq_hz == 3200);
    CHECK(p.bands[3].gain_db == doctest::Approx(-3.1));
    CHECK(p.bands[4].type == FilterType::HighShelf);
}

TEST_CASE("export then import keeps every supported field exactly") {
    const char* text =
        "# My headphones\n"
        "Preamp: -3 dB\n"
        "Preamp: -1.5 dB\n"
        "Filter 1: ON PK Fc 50 Hz Gain -3.0 dB Q 10.00\n"
        "Filter 2: ON PEQ Fc 100 Hz Gain 1.0 dB BW Oct 0.167\n"
        "Filter 3: OFF LS Fc 300 Hz Gain 5.0 dB\n"
        "Filter 4: ON LSC 10.8 dB Fc 300 Hz Gain 5.0 dB\n"
        "Filter 5: ON LS 6dB Fc 50.0 Hz Gain 7.2 dB\n"
        "Filter 6: ON HS 12dB Fc 500 Hz Gain 5.0 dB\n"
        "Filter 7: ON HPQ Fc 20.0 Hz Q 0.500\n"
        "Filter 8: ON LP Fc 8000 Hz\n"
        "Filter 9: ON BP Fc 1000 Hz Q 0.100\n"
        "Filter 10: ON NO Fc 800 Hz\n"
        "Filter 11: ON AP Fc 900 Hz Q 0.707\n"
        "Filter: ON Modal Fc 100 Hz Gain 3.0 dB Q 5.41 T60 target 100 ms\n"
        "Channel: L\n"
        "Filter: ON PK Fc 2000 Hz Gain 2,5 dB Q 1\n"
        "Channel: R\n"
        "Filter: ON PK Fc 2100 Hz Gain -2.5 dB Q 1\n";
    const auto a = import_equalizer_apo(text);
    CHECK(a.warnings.empty());
    CHECK(a.profile.preamp_db == doctest::Approx(-4.5));
    REQUIRE(a.profile.bands.size() == 14);
    CHECK_FALSE(a.profile.bands[2].enabled);
    CHECK(a.profile.bands[3].width_kind == WidthKind::ShelfSlopeDb);
    CHECK(a.profile.bands[3].width == doctest::Approx(10.8));
    CHECK(a.profile.bands[4].corner_freq);
    CHECK(a.profile.bands[12].channel == ChannelTarget::Left);
    CHECK(a.profile.bands[12].gain_db == doctest::Approx(2.5));
    CHECK(a.profile.bands[13].channel == ChannelTarget::Right);
    CHECK(a.profile.uses_channels());

    const std::string exported = export_equalizer_apo(a.profile);
    const auto b = import_equalizer_apo(exported);
    CHECK(b.warnings.empty());
    CHECK(b.profile.preamp_db == a.profile.preamp_db);
    REQUIRE(b.profile.bands.size() == a.profile.bands.size());
    for (std::size_t i = 0; i < a.profile.bands.size(); ++i) {
        const auto& x = a.profile.bands[i];
        const auto& y = b.profile.bands[i];
        CAPTURE(i);
        CHECK(x.type == y.type);
        CHECK(x.type_token == y.type_token);
        CHECK(x.enabled == y.enabled);
        CHECK(x.freq_hz == y.freq_hz); // exact: shortest round-trip formatting
        CHECK(x.gain_db == y.gain_db);
        CHECK(x.width_kind == y.width_kind);
        CHECK(x.width == y.width);
        CHECK(x.corner_freq == y.corner_freq);
        CHECK(x.channel == y.channel);
    }
    CHECK(b.profile.comments == a.profile.comments);
    // A second round trip is byte-identical.
    CHECK(export_equalizer_apo(b.profile) == exported);
}

TEST_CASE("unsupported lines are kept as comments and reported") {
    const char* text =
        "Device: Speakers\n"
        "GraphicEQ: 20 -3.2; 40 -1.0; 20000 0\n"
        "Filter: ON IIR Order 2 Coefficients 0.03 0.07 0.03 1.27 -1.84 0.72\n"
        "Channel: C\n"
        "Filter: ON PK Fc 100 Hz Gain 3 dB Q 1\n"
        "Channel: all\n"
        "Filter: ON PK Fc 100 Hz Gain 3 dB\n"   // peak without Q: invalid in Equalizer APO too
        "Filter: ON PK Fc 200 Hz Gain 1 dB Q 2\n"
        "garbage line\n";
    const auto r = import_equalizer_apo(text);
    CHECK(r.profile.bands.size() == 1);
    CHECK(r.profile.unsupported.size() == 7);
    CHECK(r.warnings.size() == 7);
    const auto out = export_equalizer_apo(r.profile);
    CHECK(out.find("# [unsupported] GraphicEQ: 20 -3.2; 40 -1.0; 20000 0\n") != std::string::npos);
    // Re-import: the kept lines are comments now, so nothing is lost or applied twice.
    const auto again = import_equalizer_apo(out);
    CHECK(again.warnings.empty());
    CHECK(again.profile.bands.size() == 1);
    CHECK(export_equalizer_apo(again.profile) == out);
}

TEST_CASE("more than 32 filters: the rest are kept, not dropped") {
    std::string text;
    for (int i = 0; i < 40; ++i) text += "Filter: ON PK Fc " + std::to_string(100 + i * 10) + " Hz Gain 1 dB Q 1\n";
    const auto r = import_equalizer_apo(text);
    CHECK(r.profile.bands.size() == 32);
    CHECK(r.profile.unsupported.size() == 8);
}

TEST_CASE("engine response matches Equalizer APO's filters") {
    struct Case { const char* line; const char* kind; double width; bool bw_or_s; bool corner; };
    const Case cases[] = {
        {"Filter: ON PK Fc 50 Hz Gain -10 dB Q 2.5", "PK", 2.5, false, false},
        {"Filter: ON PEQ Fc 100 Hz Gain 6 dB BW Oct 0.167", "PK", 0.167, true, false},
        {"Filter: ON PK Fc 12000 Hz Gain 4 dB BW Oct 1.5", "PK", 1.5, true, false},
        {"Filter: ON LPQ Fc 10000 Hz Q 0.4", "LP", 0.4, false, false},
        {"Filter: ON LP Fc 8000 Hz", "LP", std::numbers::sqrt2 / 2, false, false},
        {"Filter: ON HPQ Fc 20 Hz Q 2.0", "HP", 2.0, false, false},
        {"Filter: ON BP Fc 1000 Hz Q 0.1", "BP", 0.1, false, false},
        {"Filter: ON NO Fc 800 Hz", "NO", 30.0, false, false},
        {"Filter: ON AP Fc 900 Hz Q 0.707", "AP", 0.707, false, false},
        {"Filter: ON LS Fc 300 Hz Gain 5 dB", "LS", 0.9, true, false},
        {"Filter: ON HS Fc 1000 Hz Gain -3 dB", "HS", 0.9, true, false},
        {"Filter: ON LSC 10.8 dB Fc 300 Hz Gain 5 dB", "LS", 0.9, true, false},
        {"Filter: ON LSC Fc 105 Hz Gain 5.8 dB Q 0.7", "LS", 0.7, false, false},
        {"Filter: ON HSC Fc 100 Hz Gain -6 dB Q 0.4272", "HS", 0.4272, false, false},
        {"Filter: ON LSC Fc 200 Hz Gain 9 dB Q 2.0", "LS", 2.0, false, false}, // resonant shelf, S > 1
        {"Filter: ON LS 6dB Fc 50 Hz Gain 7.2 dB", "LS", 0.5, true, true},
        {"Filter: ON HS 12dB Fc 500 Hz Gain 5 dB", "HS", 1.0, true, true},
        {"Filter: ON HS 6dB Fc 12000 Hz Gain 10 dB", "HS", 0.5, true, true},
    };
    for (const auto& c : cases) {
        const auto r = import_equalizer_apo(c.line);
        REQUIRE(r.profile.bands.size() == 1);
        for (double fs : {44100.0, 48000.0, 96000.0, 192000.0}) {
            CAPTURE(c.line);
            CAPTURE(fs);
            CHECK(max_error_db(r.profile.bands[0], c.kind, fs, c.width, c.bw_or_s, c.corner) < 1e-6);
        }
    }
}
