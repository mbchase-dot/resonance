// UI-2: Equalizer APO / AutoEQ import and export.
#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdio>
#include <iterator>
#include <numbers>
#include <ostream>
#include <random>
#include <string>
#include <string_view>
#include <vector>

#include <doctest/doctest.h>

#include "eq_fixtures.hpp"
#include "res/config/eq_profile.hpp"
#include "res/config/limits.hpp"
#include "res/config/profile.hpp"

using namespace res::config;
using res::dsp::FilterType;

namespace {

// The biquads of the RBJ cookbook (Q, bandwidth in octaves, or shelf slope S), which
// Equalizer APO's configuration reference describes. Centre frequencies only: shelves given
// by their corner have their own test below, measured on the curve.
std::complex<double> reference_response(const std::string& kind, double fs, double f0, double gain, double width,
                                        bool width_is_bw_or_s, double f) {
    const double pi = std::numbers::pi;
    const double A = std::pow(10.0, gain / 40.0);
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

double max_error_db(const EqBand& band, const std::string& kind, double fs, double width, bool bw_or_s) {
    const auto sections = res::dsp::design(to_filter_spec(band, fs), fs);
    double worst = 0;
    for (double f = 10; f < 0.45 * fs; f *= 1.05) {
        const auto ours = sections.response(2 * std::numbers::pi * f / fs);
        const auto ref = reference_response(kind, fs, band.freq_hz, band.gain_db, width, bw_or_s, f);
        worst = std::max(worst, std::abs(20 * std::log10(std::abs(ours) / std::abs(ref))));
        worst = std::max(worst, std::abs(std::arg(ours / ref)) * 20.0); // phase, scaled so 0.001 rad ~ 0.02
    }
    return worst;
}

// The curve of a whole profile for one channel, in dB, without the notches' bottomless pits.
double curve_db(const EqProfile& p, ChannelTarget channel, double fs, double f) {
    double db = p.preamp_db;
    for (const auto& b : p.bands) {
        if (!b.enabled || (b.channel != ChannelTarget::All && b.channel != channel)) continue;
        db += std::max(res::dsp::magnitude_db(res::dsp::design(to_filter_spec(b, fs), fs), f, fs), -120.0);
    }
    return db;
}

double max_curve_difference_db(const EqProfile& a, const EqProfile& b) {
    double worst = 0;
    for (const double fs : {44100.0, 48000.0})
        for (const auto ch : {ChannelTarget::Left, ChannelTarget::Right})
            for (int i = 0; i <= 60; ++i) {
                const double f = 20.0 * std::pow(1000.0, i / 60.0); // 20 Hz to 20 kHz
                worst = std::max(worst, std::abs(curve_db(a, ch, fs, f) - curve_db(b, ch, fs, f)));
            }
    return worst;
}

// The gain of one imported filter at one frequency, at a sample rate high enough that the
// curve is the analog one the documentation talks about.
double gain_at(const std::string& line, double f) {
    const auto r = import_equalizer_apo(line);
    REQUIRE_MESSAGE(r.profile.bands.size() == 1, line);
    REQUIRE_MESSAGE(r.warnings.empty(), line);
    return curve_db(r.profile, ChannelTarget::Left, 192000.0, f);
}

bool mentions(const std::vector<std::string>& warnings, const std::string& text) {
    return std::any_of(warnings.begin(), warnings.end(),
                       [&](const std::string& w) { return w.find(text) != std::string::npos; });
}

std::string printed(const char* format, double v) {
    char buf[64];
    std::snprintf(buf, sizeof buf, format, v);
    return buf;
}

} // namespace

TEST_CASE("AutoEQ ParametricEQ.txt imports with every field, in any encoding") {
    const std::string lf = res::test::kAutoEqParametric;
    const auto r = import_equalizer_apo(lf);
    CHECK(r.ok);
    CHECK(r.warnings.empty());
    CHECK(r.profile.unsupported.empty());
    CHECK(r.profile.preamp_db == -7.3);
    struct Row { const char* token; FilterType type; double f, g, q; };
    const Row rows[] = {
        {"LSC", FilterType::LowShelf, 105, 7.1, 0.70}, {"PK", FilterType::Peak, 7450, 4.6, 1.87},
        {"PK", FilterType::Peak, 163, -2.8, 0.62},     {"PK", FilterType::Peak, 2310, -3.4, 2.45},
        {"PK", FilterType::Peak, 41, 0.9, 3.12},       {"HSC", FilterType::HighShelf, 10000, -2.6, 0.70},
        {"PK", FilterType::Peak, 912, 1.3, 1.08},      {"PK", FilterType::Peak, 3985, -0.7, 5.98},
        {"PK", FilterType::Peak, 5630, 1.5, 4.41},     {"PK", FilterType::Peak, 548, -0.4, 2.20},
    };
    REQUIRE(r.profile.bands.size() == std::size(rows));
    for (std::size_t i = 0; i < std::size(rows); ++i) {
        const auto& b = r.profile.bands[i];
        CAPTURE(i);
        CHECK(b.type == rows[i].type);
        CHECK(b.type_token == rows[i].token);
        CHECK(b.enabled);
        CHECK(b.freq_hz == rows[i].f);
        CHECK(b.gain_db == rows[i].g);
        CHECK(b.width_kind == WidthKind::Q);
        CHECK(b.width == rows[i].q);
        CHECK_FALSE(b.corner_freq);
    }
    const std::string expected = export_equalizer_apo(r.profile);
    for (const std::string& text : {res::test::with_crlf(lf), "\xEF\xBB\xBF" + lf, "\xEF\xBB\xBF" + res::test::with_crlf(lf),
                                    res::test::as_utf16(lf, false), res::test::as_utf16(res::test::with_crlf(lf), false),
                                    res::test::as_utf16(lf, true), lf.substr(0, lf.size() - 1)}) {
        const auto other = import_equalizer_apo(text);
        CHECK(other.warnings.empty());
        CHECK(export_equalizer_apo(other.profile) == expected);
    }
}

TEST_CASE("AutoEQ GraphicEQ.txt: not supported, so reported and kept whole") {
    const std::string text = res::test::autoeq_graphic();
    CHECK(std::count(text.begin(), text.end(), ';') == 126); // 127 points, as in AutoEQ's files
    CHECK(text.substr(text.rfind(';')).rfind("; 19871 ", 0) == 0);
    const auto r = import_equalizer_apo(text);
    CHECK(r.profile.bands.empty());
    CHECK(r.profile.preamp_db == 0.0);
    REQUIRE(r.warnings.size() == 1);
    CHECK(r.warnings[0].rfind("line 1: GraphicEQ", 0) == 0);
    REQUIRE(r.profile.unsupported.size() == 1);
    CHECK(r.profile.unsupported[0] == text);
}

TEST_CASE("Room EQ Wizard export: decimal commas, thousands points, empty slots") {
    const auto r = import_equalizer_apo(res::test::kRewExport);
    const auto& b = r.profile.bands;
    REQUIRE(b.size() == 9);
    CHECK(b[0].freq_hz == 43.5);
    CHECK(b[0].gain_db == -8.5);
    CHECK(b[0].width == 4.2);
    CHECK(b[1].freq_hz == 72);
    CHECK(b[1].width == 6.35);
    // "14.500 Hz" is 14500 Hz: Equalizer APO reads its own demo.txt ("8.000 Hz") that way.
    CHECK(b[2].freq_hz == 14500);
    CHECK(b[3].freq_hz == 18);
    CHECK(b[4].freq_hz == 3150);
    CHECK(b[5].freq_hz == 1250);
    CHECK(b[5].corner_freq);
    CHECK(b[6].freq_hz == 9000);
    CHECK(b[8].width == 0.707);
    CHECK(r.profile.unsupported.empty());
    REQUIRE(r.warnings.size() == 1); // the header and "None" filters say nothing about the sound
    CHECK(r.warnings[0].rfind("line 12: ", 0) == 0);
    CHECK(mentions(r.warnings, "14500 Hz"));
    CHECK(mentions(r.warnings, "3 more"));

    // Locales that separate thousands with a no-break space, in UTF-8 and in an old code page.
    CHECK(import_equalizer_apo("Filter 1: ON LP Fc 12\xC2\xA0" "500 Hz").profile.bands.at(0).freq_hz == 12500);
    const auto cp1252 = import_equalizer_apo("Filter 1: ON LP Fc 12\xA0" "500 Hz");
    CHECK(cp1252.profile.bands.at(0).freq_hz == 12500);
    CHECK(mentions(cp1252.warnings, "line 1: the text is not UTF-8"));
    // Our own export of a frequency with three decimals must not turn into thousands.
    EqProfile p;
    p.bands.resize(1);
    p.bands[0].freq_hz = 100.125;
    CHECK(import_equalizer_apo(export_equalizer_apo(p)).profile.bands.at(0).freq_hz == 100.125);
}

TEST_CASE("Equalizer APO config.txt: every command we don't support is reported") {
    const auto r = import_equalizer_apo(res::test::kApoConfig);
    CHECK(r.profile.preamp_db == -5.5);
    REQUIRE(r.profile.bands.size() == 4);
    CHECK(r.profile.bands[0].freq_hz == 62);
    CHECK(r.profile.bands[1].width_kind == WidthKind::BandwidthOct);
    CHECK(r.profile.bands[2].freq_hz == 350);
    CHECK(r.profile.bands[2].channel == ChannelTarget::Left);
    CHECK(r.profile.bands[3].freq_hz == 7000); // from after EndIf; nothing from inside the If
    CHECK(r.profile.bands[3].width == 9);
    CHECK(r.profile.comments.size() == 3);

    struct Expected { int line; const char* word; };
    const Expected expected[] = {
        {1, "device"},   {4, "example.txt"}, {10, "one channel"}, {12, "channel"},   {13, "channel"},
        {15, "GraphicEQ"}, {16, "Copy"},     {17, "room.wav"},    {18, "Delay"},     {19, "Eval"},
        {20, "formulas"}, {21, "conditions"}, {22, "inside an If"}, {23, "conditions"}, {24, "inside an If"},
        {25, "conditions"}, {26, "IIR"},     {29, "first device"}, {31, "another device"}, {32, "another device"},
    };
    REQUIRE(r.warnings.size() == std::size(expected));
    for (std::size_t i = 0; i < std::size(expected); ++i) {
        const std::string start = "line " + std::to_string(expected[i].line) + ": ";
        CAPTURE(r.warnings[i]);
        CHECK(r.warnings[i].rfind(start, 0) == 0);
        CHECK(r.warnings[i].find(expected[i].word) != std::string::npos);
    }
    CHECK(r.profile.unsupported.size() == std::size(expected)); // each one is also kept
    CHECK(import_equalizer_apo(export_equalizer_apo(r.profile)).profile.bands.size() == 4);
}

TEST_CASE("lines that apply only sometimes never change the sound unconditionally") {
    const auto count = [](const std::string& text) { return import_equalizer_apo(text).profile.bands.size(); };
    const std::string f = "Filter: ON PK Fc 100 Hz Gain 3 dB Q 1\n";
    CHECK(count("If: a\n" + f + "ElseIf: b\n" + f + "Else:\n" + f + "EndIf:\n" + f) == 1);
    CHECK(count("If: a\nIf: b\n" + f + "EndIf:\n" + f + "EndIf:\n" + f) == 1);
    CHECK(count("EndIf:\n" + f) == 1);
    CHECK(count("If: a\n" + f) == 0);
    CHECK(count("Device: A\n" + f + "Device: B\n" + f + f + "Device: a\n" + f) == 2);
    CHECK(count("Device: A\n" + f + "Device: B\n" + f + "Device: all\n" + f) == 2);
    CHECK(count("Stage: capture\n" + f + "Stage: post-mix\n" + f) == 1);
    CHECK(count("Channel: C LFE\n" + f + "Channel: r\tL\n" + f) == 1);
    CHECK(import_equalizer_apo("Device: all\nChannel: all\n" + f).warnings.empty());
    CHECK(import_equalizer_apo("Device: B\nDevice: C\nPreamp: 20 dB\n").profile.preamp_db == 0.0);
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
    struct Case { const char* line; const char* kind; double width; bool bw_or_s; };
    const Case cases[] = {
        {"Filter: ON PK Fc 50 Hz Gain -10 dB Q 2.5", "PK", 2.5, false},
        {"Filter: ON PEQ Fc 100 Hz Gain 6 dB BW Oct 0.167", "PK", 0.167, true},
        {"Filter: ON PK Fc 12000 Hz Gain 4 dB BW Oct 1.5", "PK", 1.5, true},
        {"Filter: ON LPQ Fc 10000 Hz Q 0.4", "LP", 0.4, false},
        {"Filter: ON LP Fc 8000 Hz", "LP", std::numbers::sqrt2 / 2, false},
        {"Filter: ON HPQ Fc 20 Hz Q 2.0", "HP", 2.0, false},
        {"Filter: ON BP Fc 1000 Hz Q 0.1", "BP", 0.1, false},
        {"Filter: ON NO Fc 800 Hz", "NO", 30.0, false},
        {"Filter: ON AP Fc 900 Hz Q 0.707", "AP", 0.707, false},
        {"Filter: ON LS Fc 300 Hz Gain 5 dB", "LS", 0.9, true},
        {"Filter: ON HS Fc 1000 Hz Gain -3 dB", "HS", 0.9, true},
        {"Filter: ON LSC 10.8 dB Fc 300 Hz Gain 5 dB", "LS", 0.9, true},
        {"Filter: ON LSC Fc 105 Hz Gain 5.8 dB Q 0.7", "LS", 0.7, false},
        {"Filter: ON HSC Fc 100 Hz Gain -6 dB Q 0.4272", "HS", 0.4272, false},
        {"Filter: ON LSC Fc 200 Hz Gain 9 dB Q 2.0", "LS", 2.0, false}, // resonant shelf, S > 1
    };
    for (const auto& c : cases) {
        const auto r = import_equalizer_apo(c.line);
        REQUIRE(r.profile.bands.size() == 1);
        for (double fs : {44100.0, 48000.0, 96000.0, 192000.0}) {
            CAPTURE(c.line);
            CAPTURE(fs);
            CHECK(max_error_db(r.profile.bands[0], c.kind, fs, c.width, c.bw_or_s) < 1e-6);
        }
    }
}

// Equalizer APO's configuration reference: "LS 6dB" and "LS 12dB" are shelves of 6 and 12 dB
// per octave "with corner freq.", LS, LSC and LSC x dB have "center freq." (HS the same).
//
// What those words mean on the curve, from filter theory and not from our code:
//  - centre: the point halfway up the shelf, half the gain in dB;
//  - corner: where the shelf's own pole is. A shelf of 6n dB per octave is an n-th order
//    Butterworth one, |H|^2 = g^2 (1 + (f/fz)^2n) / (1 + (f/fc)^2n) with fz = fc g^(1/n),
//    so at the corner it has dropped 3.01 dB from the full gain (less a trace for small gains).
TEST_CASE("corner shelves: the stated frequency is the 3 dB corner, the slope is the stated one") {
    for (const int n : {1, 2}) {
        for (const double gain : {-24.0, -10.0, -3.0, 2.0, 6.0, 12.0, 20.0, 28.0}) {
            for (const bool low : {true, false}) {
                const double fc = low ? 60.0 : 900.0;
                const std::string line = std::string("Filter 1: ON ") + (low ? "LS " : "HS ") + std::to_string(6 * n) +
                                         "dB Fc " + printed("%.0f", fc) + " Hz Gain " + printed("%.1f", gain) + " dB";
                CAPTURE(line);
                const double sign = gain < 0 ? -1.0 : 1.0, size = std::abs(gain);
                const double g = std::pow(10.0, size / 20.0);

                // At the corner. Without the shift from corner to centre this would be gain / 2.
                const double at_corner = size - 10.0 * std::log10(2.0 / (1.0 + 1.0 / (g * g)));
                CHECK(gain_at(line, fc) == doctest::Approx(sign * at_corner).epsilon(0.002));

                // And the whole curve, two decades either side.
                double worst = 0;
                for (double f = fc / 50; f < fc * 20 && f < 5000; f *= 1.1) {
                    const double x = low ? f / fc : fc / f; // a high shelf is the mirror image
                    const double pole = std::pow(x, 2 * n), zero = std::pow(x / std::pow(g, 1.0 / n), 2 * n);
                    const double expected = sign * (size + 10.0 * std::log10((1.0 + zero) / (1.0 + pole)));
                    worst = std::max(worst, std::abs(gain_at(line, f) - expected));
                }
                CHECK(worst < 0.03); // what the 192 kHz filter differs from the analog one at 5 kHz
            }
        }
    }
    // LS/HS with a Q use the corner too. Q 0.7071 is the 12 dB per octave shelf.
    CHECK(gain_at("Filter: ON LS Fc 80 Hz Gain 20 dB Q 0.70710678", 80) == doctest::Approx(17.03).epsilon(0.001));
    CHECK(gain_at("Filter: ON HS Fc 80 Hz Gain -20 dB Q 0.70710678", 80) == doctest::Approx(-17.03).epsilon(0.001));
}

TEST_CASE("centre shelves: half the gain at the stated frequency, slope proportional to the stated one") {
    for (const char* type : {"LS", "HS", "LSC", "HSC", "LSC 3 dB", "LSC 6 dB", "HSC 9 dB", "LSC 10.8 dB", "HSC 12 dB"}) {
        for (const double gain : {-18.0, -5.0, 4.0, 12.0, 27.0}) {
            const std::string line = std::string("Filter 1: ON ") + type + " Fc 400 Hz Gain " + printed("%.1f", gain) + " dB";
            CAPTURE(line);
            CHECK(gain_at(line, 400) == doctest::Approx(gain / 2).epsilon(0.001));

            // The cookbook: "the shelf slope, in dB/octave, remains proportional to S", S being
            // 1 at 12 dB per octave. The 12 dB per octave shelf is the Butterworth one above;
            // differentiating it at the centre gives 12.04 (g - 1) / (g + 1) dB per octave.
            const std::string t = type;
            const bool low = t[0] == 'L';
            const double stated = t.size() > 3 ? std::stod(t.substr(4)) : 10.8; // default: S = 0.9
            const double g = std::pow(10.0, gain / 20.0), step = std::pow(2.0, 1.0 / 64.0);
            const double measured = 32.0 * (gain_at(line, 400 * step) - gain_at(line, 400 / step));
            const double steepest = 40.0 * std::log10(2.0) * (g - 1) / (g + 1);
            CHECK(measured == doctest::Approx((low ? -1 : 1) * steepest * stated / 12.0).epsilon(0.005));
        }
    }
    CHECK(gain_at("Filter: ON LSC Fc 105 Hz Gain 7 dB Q 0.7", 105) == doctest::Approx(3.5).epsilon(0.001));
    CHECK(gain_at("Filter: ON HSC Fc 2000 Hz Gain -9 dB Q 1.4", 2000) == doctest::Approx(-4.5).epsilon(0.001));
}

TEST_CASE("numbers: bad ones make the line unusable, big ones are held to the limits, both with a warning") {
    struct Bad { const char* line; const char* word; };
    const Bad bad[] = {
        {"Filter: ON PK Fc nan Hz Gain 3 dB Q 1", "frequency"},
        {"Filter: ON PK Fc inf Hz Gain 3 dB Q 1", "frequency"},
        {"Filter: ON PK Fc 1e400 Hz Gain 3 dB Q 1", "frequency"},
        {"Filter: ON PK Fc 0 Hz Gain 3 dB Q 1", "outside 1 to 96000 Hz"},
        {"Filter: ON PK Fc -100 Hz Gain 3 dB Q 1", "outside"},
        {"Filter: ON PK Fc 100000 Hz Gain 3 dB Q 1", "outside"},
        {"Filter: ON PK Fc 1.5 kHz Gain 3 dB Q 1", "Hz"}, // not 1.5 Hz
        {"Filter: ON PK Fc 1.234.567 Hz Gain 3 dB Q 1", "frequency"},
        {"Filter: ON PK Fc 0x64 Hz Gain 3 dB Q 1", "Hz"},
        {"Filter: ON PK Fc 100 Hz Gain nan dB Q 1", "gain 'nan'"},
        {"Filter: ON PK Fc 100 Hz Gain -inf dB Q 1", "gain"},
        {"Filter: ON PK Fc 100 Hz Gain 1e400 dB Q 1", "gain"},
        {"Filter: ON PK Fc 100 Hz Gain +-3 dB Q 1", "gain"},
        {"Filter: ON PK Fc 100 Hz Gain \xE2\x88\x92" "3 dB Q 1", "gain"}, // U+2212, a typographic minus
        {"Filter: ON PK Fc 100 Hz Gain 3 Q 1", "dB"},
        {"Filter: ON PK Fc 100 Hz Q 1", "no gain"},
        {"Filter: ON PK Fc 100 Hz Gain 3 dB Q nan", "Q"},
        {"Filter: ON PK Fc 100 Hz Gain 3 dB Q -1", "above 0"},
        {"Filter: ON PK Fc 100 Hz Gain 3 dB BW Oct inf", "bandwidth"},
        // These types have a default width. An unreadable one must not fall back to it.
        {"Filter: ON LSC Fc 100 Hz Gain 3 dB Q nan", "Q"},
        {"Filter: ON LSC Fc 100 Hz Gain 3 dB Q 1e999", "Q"},
        {"Filter: ON LPQ Fc 100 Hz Q x", "Q"},
        {"Filter: ON NO Fc 100 Hz BW 0.1", "Oct"},
        {"Filter: ON LSC 1e400 dB Fc 100 Hz Gain 3 dB", "slope '1e400'"},
        {"Filter: ON LSC nan dB Fc 100 Hz Gain 3 dB", "slope 'nan'"},
        {"Filter: ON LSC 6 Fc 100 Hz Gain 3 dB", "dB"},
        {"Preamp: nan dB", "preamp"},
        {"Preamp: -inf dB", "preamp"},
        {"Preamp: -1e400 dB", "preamp"},
        {"Preamp:", "preamp"},
    };
    for (const auto& c : bad) {
        const auto r = import_equalizer_apo(c.line);
        CAPTURE(c.line);
        CHECK(r.profile.bands.empty());
        CHECK(r.profile.preamp_db == 0.0);
        REQUIRE(r.warnings.size() == 1);
        CHECK(r.warnings[0].rfind("line 1: ", 0) == 0);
        CHECK(r.warnings[0].find(c.word) != std::string::npos);
        CHECK(r.profile.unsupported.size() == 1);
    }

    struct Moved { const char* line; double gain, width, freq = 100; };
    const Moved moved[] = {
        {"Filter: ON PK Fc 100 Hz Gain 40 dB Q 1", 30, 1},
        {"Filter: ON PK Fc 0.5 Hz Gain 3 dB Q 1", 3, 1, 1},
        {"Filter: ON PK Fc 100 Hz Gain -1e300 dB Q 1", -30, 1},
        {"Filter: ON PK Fc 100 Hz Gain 3 dB Q 1e9", 3, 100},
        {"Filter: ON PK Fc 100 Hz Gain 3 dB Q 0.001", 3, 0.025},
        {"Filter: ON PEQ Fc 100 Hz Gain 3 dB BW Oct 50", 3, 10},
        {"Filter: ON LSC Fc 100 Hz Gain 3 dB Q 60", 3, 5},
        {"Filter: ON LSC 0.01 dB Fc 100 Hz Gain 3 dB", 3, 0.6},
    };
    for (const auto& c : moved) {
        const auto r = import_equalizer_apo(c.line);
        CAPTURE(c.line);
        REQUIRE(r.profile.bands.size() == 1);
        CHECK(r.profile.bands[0].freq_hz == c.freq);
        CHECK(r.profile.bands[0].gain_db == c.gain);
        CHECK(r.profile.bands[0].width == c.width);
        REQUIRE(r.warnings.size() == 1);
        CHECK(r.warnings[0].find("line 1: ") == 0);
        CHECK(r.warnings[0].find(" is outside ") != std::string::npos);
    }
    const auto loud = import_equalizer_apo("Preamp: 1e300 dB\nPreamp: 1e300 dB\n");
    CHECK(loud.profile.preamp_db == 30);
    CHECK(mentions(loud.warnings, "line 2: preamp"));
    CHECK(import_equalizer_apo("Preamp: 9e307 dB\nPreamp: 1.7e308 dB\nPreamp: -1.7e308 dB\nPreamp: -1.7e308 dB").profile.preamp_db == -120);
    CHECK(import_equalizer_apo("Preamp: -200 dB\nPreamp: 190 dB").profile.preamp_db == -10); // the sum counts

    // Decimal comma, missing "dB" after a preamp (Equalizer APO accepts both).
    CHECK(import_equalizer_apo("Preamp: -6,5 dB").profile.preamp_db == -6.5);
    const auto bare = import_equalizer_apo("Preamp: -6.5");
    CHECK(bare.profile.preamp_db == -6.5);
    CHECK(bare.warnings.empty());
}

TEST_CASE("a shelf too steep for its gain gets the steepest stable slope") {
    // Without the limit the poles sit on the unit circle and the filter never stops ringing.
    const auto r = import_equalizer_apo("Filter: ON LSC 300 dB Fc 300 Hz Gain 20 dB");
    REQUIRE(r.profile.bands.size() == 1);
    CHECK(mentions(r.warnings, "slope 300 dB per octave is outside"));
    const auto s = res::dsp::design(to_filter_spec(r.profile.bands[0], 48000.0), 48000.0);
    CHECK(std::abs(s.sections[0].a2) < 0.999);
}

TEST_CASE("odd but usable filter lines: used like Equalizer APO does, and mentioned") {
    struct Case { const char* line; WidthKind kind; double width; const char* word; };
    const Case cases[] = {
        {"Filter: ON PK Fc 100 Hz Gain 3 dB Q 1 Gain 9 dB", WidthKind::Q, 1, "second gain"},
        {"Filter: ON PK Fc 100 Hz Gain 3 dB Q 1 BW Oct 2", WidthKind::BandwidthOct, 2, "Q was ignored"},
        {"Filter: ON LSC 6 dB Fc 100 Hz Gain 3 dB Q 1", WidthKind::ShelfSlopeDb, 6, "Q was ignored"},
        {"Filter: ON LSC Fc 100 Hz Gain 3 dB BW Oct 2", WidthKind::Default, 0, "bandwidth was ignored"},
        {"Filter: ON PK 6 dB Fc 100 Hz Gain 3 dB Q 1", WidthKind::Q, 1, "slope was ignored"},
        {"Filter: ON PK Fc 100 Hz Gain 3 dB Q 1 please", WidthKind::Q, 1, "'please'"},
        {"Filter:ON PK Fc100Hz Gain3dB Q1", WidthKind::Q, 1, ""},
        {"Filter: ON PK Q 1 Gain +3 dB Fc 1e2 Hz", WidthKind::Q, 1, ""},
    };
    for (const auto& c : cases) {
        const auto r = import_equalizer_apo(c.line);
        CAPTURE(c.line);
        REQUIRE(r.profile.bands.size() == 1);
        CHECK(r.profile.bands[0].freq_hz == 100);
        CHECK(r.profile.bands[0].gain_db == 3);
        CHECK(r.profile.bands[0].width_kind == c.kind);
        CHECK(r.profile.bands[0].width == c.width);
        CHECK(r.warnings.size() == (*c.word ? 1 : 0));
        CHECK((!*c.word || mentions(r.warnings, c.word)));
    }
}

// U5. Equalizer APO compares commands with == ("Filter" with the start of the name) and reads
// filter lines with case-sensitive regular expressions: FilterEngine.cpp, *FilterFactory.cpp in
// https://sourceforge.net/p/equalizerapo/code/HEAD/tree/trunk/
TEST_CASE("lines that Equalizer APO ignores because of capital and small letters are not applied, and named") {
    struct Case { const char *line, *right, *written; };
    const Case ignored[] = {
        {"filter 1: ON PK Fc 100 Hz Gain 3 dB Q 1", "Filter", "filter"},
        {"FILTER: ON PK Fc 100 Hz Gain 3 dB Q 1", "Filter", "FILTER"},
        {"Filter: on PK Fc 100 Hz Gain 3 dB Q 1", "ON", "on"},
        {"Filter: Off PK Fc 100 Hz Gain 3 dB Q 1", "OFF", "Off"},
        {"Filter: ON pk Fc 100 Hz Gain 3 dB Q 1", "PK", "pk"},
        {"Filter: ON modal Fc 100 Hz Gain 3 dB Q 1", "Modal", "modal"},
        {"Filter: ON PK fc 100 Hz Gain 3 dB Q 1", "Fc", "fc"},
        {"Filter: ON PK FC 100 Hz Gain 3 dB Q 1", "Fc", "FC"},
        {"Filter: ON PK Fc 100 hz Gain 3 dB Q 1", "Hz", "hz"},
        {"Filter: ON LSC Fc 100HZ Gain 3 dB Q 1", "Hz", "HZ"},
        {"Filter: ON PK Fc 100 Hz gain 3 dB Q 1", "Gain", "gain"},
        {"Filter: ON HSC Fc 100 Hz Gain 3 db Q 1", "dB", "db"},
        {"Filter: ON PK Fc 100 Hz Gain 3 dB q 1", "Q", "q"},
        {"Filter: ON AP Fc 100 Hz bw Oct 1", "BW", "bw"},
        {"Filter: ON PEQ Fc 100 Hz Gain 3 dB BW oct 1", "Oct", "oct"},
        {"filter:on pk fc100hz gain3db q1", "Filter", "filter"},
        {"preamp: -3 dB", "Preamp", "preamp"},
        {"PREAMP: -3 dB", "Preamp", "PREAMP"},
        {"include: more.txt", "Include", "include"},
        {"graphicEQ: 20 0; 40 1", "GraphicEQ", "graphicEQ"},
    };
    for (const auto& c : ignored) {
        const auto r = import_equalizer_apo(c.line);
        CAPTURE(c.line);
        CHECK(r.profile.bands.empty());
        CHECK(r.profile.preamp_db == 0.0);
        REQUIRE(r.warnings.size() == 1);
        CHECK(r.warnings[0].rfind("line 1: not applied, Equalizer APO ignores it because of capital and small letters: write '" + std::string(c.right) +
                                      "', not '" + c.written + "'", 0) == 0);
        CHECK(r.profile.unsupported == std::vector<std::string>{c.line});
    }
    // A width that Equalizer APO doesn't see leaves the filter with its default one.
    struct Default { const char *line, *right; FilterType type; };
    const Default defaults[] = {
        {"Filter: ON LSC Fc 100 Hz Gain 3 dB q 1", "'Q', not 'q'", FilterType::LowShelf},
        {"Filter: ON LS 6 db Fc 100 Hz Gain 3 dB", "'dB', not 'db'", FilterType::LowShelf},
        {"Filter: ON LPQ Fc 100 Hz q 2", "'Q', not 'q'", FilterType::LowPass},
        {"Filter: ON NO Fc 100 Hz BW OCT 2", "'Oct', not 'OCT'", FilterType::Notch},
    };
    for (const auto& c : defaults) {
        const auto r = import_equalizer_apo(c.line);
        CAPTURE(c.line);
        REQUIRE(r.profile.bands.size() == 1);
        CHECK(r.profile.bands[0].type == c.type);
        CHECK(r.profile.bands[0].width_kind == WidthKind::Default);
        CHECK_FALSE(r.profile.bands[0].corner_freq);
        REQUIRE(r.warnings.size() == 1);
        CHECK(mentions(r.warnings, c.right));
    }
    // The command that isn't one changes nothing for the lines below it.
    const std::string f = "Filter: ON PK Fc 100 Hz Gain 3 dB Q 1\n";
    for (const char* line : {"device: B", "DEVICE:", "if: a", "else:", "channel: C", "Stages: capture", "stage: capture"}) {
        const auto r = import_equalizer_apo(std::string("Channel: L\n") + line + "\n" + f);
        CAPTURE(line);
        REQUIRE(r.profile.bands.size() == 1);
        CHECK(r.profile.bands[0].channel == ChannelTarget::Left);
        CHECK(r.warnings.size() == 1);
    }
    CHECK(import_equalizer_apo("If: a\nendif:\n" + f).profile.bands.empty());
    CHECK(import_equalizer_apo("Device: A\nDevice: B\ndevice: A\n" + f).profile.bands.empty());
    // These it reads in any case.
    const auto any = import_equalizer_apo("Device: ALL\nChannel: l\nPreamp: 0 DB\nChannel: All\nPreamp: -2 db\n" + f);
    CHECK(any.profile.preamp_db == -2);
    CHECK(any.profile.bands.size() == 1);
    CHECK(any.warnings.size() == 1); // the preamp for one channel
}

TEST_CASE("a Device line without a name matches no device, as in Equalizer APO") {
    const std::string f = "Filter: ON PK Fc 100 Hz Gain 3 dB Q 1\n";
    for (const char* device : {"Device:", "Device: ", "Device: ;", "Device: ; ;\t"}) {
        CAPTURE(device);
        const auto r = import_equalizer_apo(std::string(device) + "\nPreamp: -3 dB\n" + f);
        CHECK(r.profile.bands.empty());
        CHECK(r.profile.preamp_db == 0.0);
        REQUIRE(r.warnings.size() == 3);
        CHECK(r.warnings[0].rfind("line 1: without a name this matches no device in Equalizer APO", 0) == 0);
        CHECK(r.warnings[1].rfind("line 2: not applied, the Device line above it names no device", 0) == 0);
        CHECK(r.warnings[2].rfind("line 3: not applied, the Device line above it names no device", 0) == 0);
        // It isn't "the first device", and the next Device line ends it.
        CHECK(import_equalizer_apo(std::string(device) + "\n" + f + "Device: A\n" + f).profile.bands.size() == 1);
        CHECK(import_equalizer_apo("Device: A\n" + f + device + "\n" + f + "Device: A\n" + f).profile.bands.size() == 2);
        CHECK(import_equalizer_apo(std::string(device) + "\n" + f + "Device: all\n" + f).profile.bands.size() == 1);
    }
    CHECK(import_equalizer_apo("Device: ; all\n" + f).profile.bands.size() == 1);
}

TEST_CASE("three digits after the point: the warning says how it is read and how to write the other") {
    // U4. Equalizer APO: BiQuadFilterFactory::getFreq.
    struct Case { const char *fc, *read, *other, *write; bool usable; };
    const Case cases[] = {
        {"105.000", "105000 Hz", "for 105 Hz", "'Fc 105 Hz'", false},
        {"105,000", "105000 Hz", "for 105 Hz", "'Fc 105 Hz'", false},
        {"120.125", "120125 Hz", "for 120.125 Hz", "'Fc 120.1250 Hz'", false},
        {"8.000", "8000 Hz", "for 8 Hz", "'Fc 8 Hz'", true},
        {"62.500", "62500 Hz", "for 62.5 Hz", "'Fc 62.5 Hz'", true},
    };
    for (const auto& c : cases) {
        const auto r = import_equalizer_apo(std::string("Filter: ON PK Fc ") + c.fc + " Hz Gain 3 dB Q 1");
        CAPTURE(c.fc);
        CHECK(r.profile.bands.size() == (c.usable ? 1u : 0u));
        CHECK(mentions(r.warnings, std::string("line 1: ") + (c.usable ? "Equalizer APO reads" : "frequency " + std::string(c.read) + " is outside 1 to 96000 Hz. Equalizer APO reads")));
        CHECK(mentions(r.warnings, std::string("reads 'Fc ") + c.fc + " Hz' as " + c.read + ","));
        CHECK(mentions(r.warnings, std::string(c.other) + " write " + c.write));
        // The advice works.
        const std::string advice = c.write;
        const auto fixed = import_equalizer_apo("Filter: ON PK " + advice.substr(1, advice.size() - 2) + " Gain 3 dB Q 1");
        REQUIRE(fixed.profile.bands.size() == 1);
        CHECK(fixed.warnings.empty());
        CHECK("for " + printed("%.6g", fixed.profile.bands[0].freq_hz) + " Hz" == std::string(c.other));
    }
    // A corner shelf can end up out of range at a lower frequency.
    CHECK(mentions(import_equalizer_apo("Filter: ON LS 6dB Fc 60.000 Hz Gain 20 dB").warnings, "for 60 Hz write 'Fc 60 Hz'"));
    // Only the frequency that counts is explained, and only if that is the problem.
    CHECK_FALSE(mentions(import_equalizer_apo("Filter: ON PK Fc 100 Hz Gain 3 dB Q 1 Fc 8.000 Hz").warnings, "thousands"));
    CHECK_FALSE(mentions(import_equalizer_apo("Filter: ON PK Fc 8.000 Hz Gain 3 dB").warnings, "thousands"));
}

TEST_CASE("a corner shelf centred below 1 Hz is moved there with a warning") {
    // U6. The centre is |gain| / 80 / S decades below the corner of a high shelf, S being the
    // slope / 12.
    for (const double slope : {0.6, 1.0, 2.0, 6.0}) {
        for (const double gain : {-30.0, -12.0, 3.0, 20.0, 30.0}) {
            const double centre = 25.0 * std::pow(10.0, -std::abs(gain) / 80.0 * 12.0 / slope);
            const std::string line = "Filter: ON HS " + printed("%.1f", slope) + " dB Fc 25 Hz Gain " + printed("%.0f", gain) + " dB";
            CAPTURE(line);
            const auto r = import_equalizer_apo(line);
            REQUIRE(r.profile.bands.size() == 1);
            const double played = to_filter_spec(r.profile.bands[0], 48000.0).freq_hz;
            if (centre >= 1.0) {
                CHECK(r.warnings.empty());
                CHECK(played == doctest::Approx(centre).epsilon(1e-9));
            } else {
                REQUIRE(r.warnings.size() == 1);
                CHECK(r.warnings[0].find("line 1: with this gain and slope the shelf's centre is at " + printed("%.4g", centre).substr(0, 4)) == 0);
                CHECK(r.warnings[0].find("below 1 Hz; it was moved there") != std::string::npos);
                CHECK(played == 1.0);
                // What is stored is what is played: no second warning.
                const auto again = import_equalizer_apo(export_equalizer_apo(r.profile));
                CHECK(again.warnings.empty());
                CHECK(to_filter_spec(again.profile.bands.at(0), 48000.0).freq_hz == 1.0);
            }
        }
    }
    const auto sum = import_equalizer_apo("Preamp: 1e308 dB\nPreamp: 1e307 dB\nPreamp: -1e307 dB\n");
    CHECK(mentions(sum.warnings, "line 1: the sum of the preamps"));
}

TEST_CASE("hostile files: long lines, control characters, bad encodings") {
    const std::string good = "Filter 9: ON PK Fc 1000 Hz Gain 1 dB Q 1\n";
    // D6: std::regex overflowed the stack on about 30,000 characters.
    for (const std::size_t n : {30'000u, 60'000u}) {
        const auto r = import_equalizer_apo("Filter 1: ON PK" + std::string(n, ' ') + "Fc 100 Hz Gain 1 dB Q 1\n" + good);
        CHECK(r.profile.bands.size() == 2);
        CHECK(r.warnings.empty());
    }
    // Any command with any junk after it. Everything stays on its own line.
    const char* const starts[] = {"", "#", "Filter 1: ON PK ", "Filter 1: ON PK Fc 1", "Filter: ON LSC Fc 1 Hz Gain ", "Preamp: ",
                                  "Channel: ", "Device: ", "Include: ", "If: ", "EndIf: "};
    const std::string fills[] = {" ", "a", "1", "e", ".", "-", ":", "`", "\t", "\xC2\xA0", "\xE2", "Q 1 ", "Fc ", ";"};
    for (const auto& fill : fills) {
        std::string junk;
        while (junk.size() < limits::kMaxLineBytes) junk += fill;
        for (const char* start : starts) {
            for (const std::size_t size : {std::size_t{40'000}, junk.size()}) { // under and over the line limit
                const std::string line = start + junk.substr(0, size) + (size > 40'000 ? "x" : "");
                const auto r = import_equalizer_apo("EndIf:\n" + line + "\nDevice: all\nEndIf:\nChannel: all\n" + good);
                CAPTURE(start);
                CAPTURE(fill);
                CAPTURE(size);
                CHECK(r.profile.bands.size() == 1);
                if (line.size() > limits::kMaxLineBytes) CHECK(mentions(r.warnings, "line 2: the line is longer than"));
            }
        }
    }

    // A zero byte, a lone carriage return, other control characters: the line is not used.
    using namespace std::string_literals;
    for (const std::string& line : {"Filter: ON PK Fc 100 Hz Gain 3 dB\0 Q 1"s, "Filter: ON PK Fc 100 Hz\rGain 3 dB Q 1"s,
                                    "Preamp: 9\x1B dB"s, "\0Preamp: 9 dB"s}) {
        const auto r = import_equalizer_apo("\n" + line + "\r\n" + good);
        CHECK(r.profile.bands.size() == 1);
        CHECK(r.profile.preamp_db == 0.0);
        REQUIRE(r.warnings.size() == 1);
        CHECK(r.warnings[0].rfind("line 2: the line contains a", 0) == 0);
    }
    // UTF-16 without its marker can't be told apart from binary data: nothing applies, all reported.
    const std::string utf16 = res::test::as_utf16(res::test::kAutoEqParametric, false).substr(2);
    const auto no_bom = import_equalizer_apo(utf16);
    CHECK(no_bom.profile.bands.empty());
    CHECK(mentions(no_bom.warnings, "UTF-16"));
    // A truncated UTF-16 file and lone surrogates.
    CHECK(import_equalizer_apo("\xFF\xFE\x00\xD8"s + "a").profile.bands.empty());
    CHECK(import_equalizer_apo("\xFF\xFE").warnings.empty());

    // Bytes that aren't UTF-8 end up as valid text.
    const auto latin = import_equalizer_apo("# Kopfh\xF6rer \x93\n" + good);
    CHECK(latin.profile.comments.at(0) == "Kopfh\xC3\xB6rer \xEF\xBF\xBD");
    CHECK(latin.profile.bands.size() == 1);
    CHECK(mentions(latin.warnings, "line 1: the text is not UTF-8"));
}

TEST_CASE("hostile files: huge ones stay within fixed limits") {
    const std::string good = "Filter 9: ON PK Fc 1000 Hz Gain 1 dB Q 1\n";
    // Two million lines that are all wrong, or all comments, with a good one at the end.
    for (const char* line : {"x\n", "#\n"}) {
        std::string text;
        while (text.size() < 4'000'000) text += line;
        const auto r = import_equalizer_apo(text + good);
        CHECK(r.ok);
        CHECK(r.profile.bands.size() == 1);
        CHECK(r.warnings.size() <= limits::kMaxWarnings + 1);
        CHECK(r.profile.comments.size() <= limits::kMaxKeptLines);
        CHECK(r.profile.unsupported.size() <= limits::kMaxKeptLines);
        CHECK(!r.warnings.empty()); // what was left out is reported
    }
    // Four million filters.
    std::string filters;
    while (filters.size() < limits::kMaxFileBytes - good.size()) filters += good;
    const auto many = import_equalizer_apo(filters);
    CHECK(many.profile.bands.size() == EqProfile::kMaxBands);
    CHECK(mentions(many.warnings, "more than 32 filters"));
    CHECK(mentions(many.warnings, "not shown"));
    // Too large: refused whole. Half a file could sound like anything.
    const auto big = import_equalizer_apo(good + std::string(limits::kMaxFileBytes, '\n'));
    CHECK_FALSE(big.ok);
    CHECK(big.profile.bands.empty());
    CHECK(big.warnings.size() == 1);
}

TEST_CASE("text fields can't become commands in an exported file") {
    const std::string live = "Filter 9: ON PK Fc 1000 Hz Gain 20 dB Q 1";
    for (const std::string br : {"\n", "\r\n", "\r", "\n\n", "\xE2\x80\xA8", "\xC2\x85", "\v", "\x1C"}) {
        EqProfile p;
        p.comments = {"hi" + br + live, br + "Preamp: 20 dB" + br};
        p.unsupported = {"GraphicEQ: 20 0" + br + live, live};
        p.bands.resize(1);
        p.bands[0].type_token = "PK Fc 1 Hz" + br + live + br;
        const std::string text = export_equalizer_apo(p);
        int commands = 0;
        std::string_view rest = text;
        while (!rest.empty()) {
            const auto nl = rest.find('\n');
            REQUIRE(nl != std::string_view::npos);
            if (rest.front() != '#') ++commands;
            rest.remove_prefix(nl + 1);
        }
        CHECK(commands == 2); // Preamp and the one real filter
        CHECK(text.find('\r') == std::string::npos);
        const auto r = import_equalizer_apo(text);
        CHECK(r.warnings.empty());
        CHECK(r.profile.preamp_db == 0.0);
        REQUIRE(r.profile.bands.size() == 1);
        CHECK(r.profile.bands[0].gain_db == 0.0);
    }
    // Numbers that can't be written are left out, as a comment.
    EqProfile p;
    p.preamp_db = std::nan("");
    p.bands.resize(3);
    p.bands[0].freq_hz = std::nan("");
    p.bands[1].gain_db = HUGE_VAL;
    const auto r = import_equalizer_apo(export_equalizer_apo(p));
    CHECK(r.warnings.empty());
    CHECK(r.profile.bands.size() == 1);
    CHECK(r.profile.comments.size() == 3);
}

TEST_CASE("round trip: import, export (text and TOML), import gives the same curve for 400 random files") {
    std::mt19937 rng(20261221);
    const auto pick = [&](int n) { return static_cast<int>(rng() % static_cast<unsigned>(n)); };
    const auto uniform = [&](double lo, double hi) { return lo + (hi - lo) * (static_cast<double>(rng()) / 4294967296.0); };
    // Written the way different programs do: decimals, decimal comma, exponent, padding.
    const auto num = [&](double v) {
        const char* const formats[] = {"%.0f", "%.1f", "%.2f", "%.4f", "%.8f", "%.17g", "%.6e", "%8.2f"};
        std::string t = printed(formats[pick(8)], v);
        if (pick(4) == 0) std::replace(t.begin(), t.end(), '.', ',');
        return t;
    };
    const char* const types[] = {"PK", "PEQ", "Modal", "LP", "LPQ", "HP", "HPQ", "BP", "LS", "HS", "LSC", "HSC", "NO", "AP"};
    double worst_round_trip = 0, worst_import = 0;
    int bands = 0, too_wide = 0;
    for (int file = 0; file < 400; ++file) {
        std::string text = "Preamp: " + num(uniform(-20, 3)) + " dB\n";
        for (int i = 0, n = 1 + pick(20); i < n; ++i) {
            if (pick(6) == 0) text += pick(3) == 0 ? "Channel: all\n" : pick(2) == 0 ? "Channel: L\n" : "Channel: 2\n";
            const std::string type = types[pick(14)];
            const bool shelf = type[1] == 'S', gain = shelf || type[0] == 'P' || type == "Modal";
            const double hz = 20.0 * std::pow(1000.0, uniform(0, 1));
            // Two or more decimals would be ambiguous with thousands at exactly three; none here has three.
            text += "Filter " + std::to_string(i + 1) + ": " + (pick(8) == 0 ? "OFF " : "ON ") + type;
            const int width = pick(3);
            if (shelf && width == 1) text += " " + printed("%.2f", uniform(3, 14)) + " dB";
            text += " Fc " + num(hz) + " Hz";
            if (gain) text += " Gain " + num(uniform(-15, 15)) + " dB";
            const bool must = gain ? !shelf : type == "AP";
            if (width == 0 || (must && width == 2)) text += " Q " + printed("%.3f", shelf ? uniform(0.3, 1.5) : uniform(0.2, 12));
            else if (!shelf && width == 1) text += " BW Oct " + printed("%.3f", uniform(0.05, 3));
            text += "\n";
        }
        const auto a = import_equalizer_apo(text);
        CAPTURE(text);
        // Only the notes about filters near 20 kHz that a 44.1 kHz device can't do exactly.
        REQUIRE(std::all_of(a.warnings.begin(), a.warnings.end(), [](const std::string& w) { return w.find("on a 44.1 kHz device") != std::string::npos; }));
        const auto b = import_equalizer_apo(export_equalizer_apo(a.profile));
        REQUIRE(b.warnings.size() == a.warnings.size());
        REQUIRE(b.profile.bands.size() == a.profile.bands.size());
        worst_round_trip = std::max(worst_round_trip, max_curve_difference_db(a.profile, b.profile));
        Profile stored;
        stored.eq = a.profile;
        const auto c = profile_from_toml(profile_to_toml(stored));
        REQUIRE(c.ok);
        REQUIRE(c.warnings.empty());
        worst_round_trip = std::max(worst_round_trip, max_curve_difference_db(a.profile, c.profile.eq));
        bands += static_cast<int>(a.profile.bands.size());

        // And the first import is right: against the cookbook, from the numbers read back out.
        for (const auto& x : a.profile.bands) {
            if (x.corner_freq) continue;
            const char* const kinds[] = {"PK", "LS", "HS", "LP", "HP", "NO", "BP", "AP"};
            const bool is_q = x.width_kind == WidthKind::Q, is_shelf = x.type == FilterType::LowShelf || x.type == FilterType::HighShelf;
            double w = x.width;
            if (x.width_kind == WidthKind::ShelfSlopeDb) w /= 12.0;
            if (x.width_kind == WidthKind::Default) w = is_shelf ? 0.9 : x.type == FilterType::Notch ? 30.0 : std::sqrt(0.5);
            const bool bw_or_s = !is_q && (x.width_kind != WidthKind::Default || is_shelf);
            // The engine holds Q at 0.025 or more. A bandwidth of some octaves near 20 kHz needs
            // less, so it can't be exact there; the import warns about it.
            if (x.width_kind == WidthKind::BandwidthOct) {
                const double w0 = 2 * std::numbers::pi * x.freq_hz / 48000.0;
                if (0.5 / std::sinh(std::numbers::ln2 / 2 * w * w0 / std::sin(w0)) < 0.025) {
                    CHECK(mentions(a.warnings, "too wide to reach"));
                    ++too_wide;
                    continue;
                }
            }
            const auto s = res::dsp::design(to_filter_spec(x, 48000.0), 48000.0);
            for (const double f : {20.0, 200.0, 2000.0, 20000.0}) {
                const auto ref = reference_response(kinds[static_cast<int>(x.type)], 48000.0, x.freq_hz, x.gain_db, w, bw_or_s, f);
                const double ref_db = std::max(20.0 * std::log10(std::abs(ref) + 1e-30), -100.0);
                const double got_db = std::max(res::dsp::magnitude_db(s, f, 48000.0), -100.0);
                worst_import = std::max(worst_import, std::abs(got_db - ref_db));
            }
        }
    }
    MESSAGE(bands, " bands; worst difference after a round trip ", worst_round_trip, " dB, from the cookbook ", worst_import, " dB (",
            too_wide, " bands too wide for the engine skipped)");
    CHECK(too_wide < bands / 100);
    CHECK(worst_round_trip < 0.01);
    CHECK(worst_import < 0.01);
}
