// UI-2 part 2: profile TOML format.
#include <algorithm>
#include <ostream>
#include <string>
#include <vector>

#include <doctest/doctest.h>

#include "res/config/limits.hpp"
#include "res/config/profile.hpp"

using namespace res::config;

namespace {

bool mentions(const std::vector<std::string>& messages, const std::string& text) {
    return std::any_of(messages.begin(), messages.end(),
                       [&](const std::string& m) { return m.find(text) != std::string::npos; });
}

ProfileParse with_eq(const std::string& eq_lines) { return profile_from_toml("schema = 1\n[eq]\n" + eq_lines + "\n"); }

} // namespace

TEST_CASE("profile round-trips through TOML with every field") {
    const char* apo =
        "# from AutoEQ\n"
        "Preamp: -6.1 dB\n"
        "Filter 1: ON LSC Fc 105 Hz Gain 6.4 dB Q 0.70\n"
        "Filter 2: ON PEQ Fc 100 Hz Gain 1.0 dB BW Oct 0.167\n"
        "Filter 3: OFF LS 6dB Fc 50 Hz Gain 7.2 dB\n"
        "Filter 4: ON NO Fc 800 Hz\n"
        "Channel: R\n"
        "Filter 5: ON PK Fc 3169.5 Hz Gain -1.7 dB Q 3.89\n"
        "GraphicEQ: 20 -3; 20000 0\n";
    Profile p;
    p.name = "HD 650 \"AutoEQ\"";
    p.has_device = true;
    p.device = {"{0.0.0.00000000}.{a1b2}", "Headphones (MOONRIVER 3)"};
    p.eq = import_equalizer_apo(apo).profile;
    p.limiter = {false, -0.5, 250.0};

    const std::string text = profile_to_toml(p);
    const auto r = profile_from_toml(text);
    REQUIRE(r.ok);
    CHECK(r.warnings.empty());
    const auto& q = r.profile;
    CHECK(q.name == p.name);
    CHECK(q.has_device);
    CHECK(q.device.endpoint_id == p.device.endpoint_id);
    CHECK(q.device.friendly_name == p.device.friendly_name);
    CHECK(q.eq.preamp_db == p.eq.preamp_db);
    CHECK(q.eq.comments == p.eq.comments);
    CHECK(q.eq.unsupported == p.eq.unsupported);
    REQUIRE(q.eq.bands.size() == p.eq.bands.size());
    for (std::size_t i = 0; i < p.eq.bands.size(); ++i) {
        const auto& a = p.eq.bands[i];
        const auto& b = q.eq.bands[i];
        CAPTURE(i);
        CHECK(a.type == b.type);
        CHECK(a.type_token == b.type_token);
        CHECK(a.enabled == b.enabled);
        CHECK(a.freq_hz == b.freq_hz);
        CHECK(a.gain_db == b.gain_db);
        CHECK(a.width_kind == b.width_kind);
        CHECK(a.width == b.width);
        CHECK(a.corner_freq == b.corner_freq);
        CHECK(a.channel == b.channel);
    }
    CHECK(q.limiter.enabled == false);
    CHECK(q.limiter.ceiling_db == -0.5);
    CHECK(q.limiter.release_ms == 250.0);
    // Stable: writing what we read gives the same text.
    CHECK(profile_to_toml(q) == text);
    // And back out to Equalizer APO text unchanged.
    CHECK(export_equalizer_apo(q.eq) == export_equalizer_apo(p.eq));
}

TEST_CASE("hand-written profile: defaults, integers, clamping and bad bands") {
    const char* text = R"(
schema = 1
name = "Hand made"

[[eq.band]]
type = "pk"
freq_hz = 100
gain_db = 3
q = 1

[[eq.band]]
type = "WOBBLE"
freq_hz = 100

[[eq.band]]
type = "PK"
freq_hz = 200
gain_db = 2

[[eq.band]]
type = "HS"
freq_hz = 8000
gain_db = 50

[limiter]
ceiling_db = 3.0
)";
    const auto r = profile_from_toml(text);
    REQUIRE(r.ok);
    REQUIRE(r.profile.eq.bands.size() == 2);
    CHECK(r.profile.eq.bands[0].type_token == "PK");
    CHECK(r.profile.eq.bands[0].freq_hz == 100.0);
    CHECK(r.profile.eq.bands[1].gain_db == 30.0);
    CHECK(r.profile.eq.bands[1].width_kind == WidthKind::Default);
    CHECK_FALSE(r.profile.eq.bands[1].corner_freq);
    CHECK(r.profile.limiter.ceiling_db == 0.0);
    CHECK(r.profile.limiter.enabled);
    CHECK(r.warnings.size() == 4); // unknown type, peak without q, gain clamped, ceiling clamped
    CHECK_FALSE(r.profile.has_device);
}

TEST_CASE("broken or future files are refused with a reason") {
    CHECK_FALSE(profile_from_toml("schema = 1\nname = \"x").ok);
    const auto future = profile_from_toml("schema = 99\n");
    CHECK_FALSE(future.ok);
    REQUIRE(future.errors.size() == 1);
    CHECK(future.errors[0].find("newer") != std::string::npos);
    CHECK_FALSE(profile_from_toml("name = \"no schema\"\n").ok);
}

TEST_CASE("TOML numbers: NaN, infinity and wrong types are never used, and always reported") {
    for (const std::string bad : {"nan", "-nan", "inf", "-inf", "\"3\"", "true", "[1]", "1979-05-27"}) {
        CAPTURE(bad);
        const auto r = profile_from_toml("schema = 1\n[eq]\npreamp_db = " + bad + "\n[limiter]\nceiling_db = " + bad +
                                         "\nrelease_ms = " + bad + "\n");
        REQUIRE(r.ok);
        CHECK(r.profile.eq.preamp_db == 0.0);
        CHECK(r.profile.limiter.ceiling_db == -1.0);
        CHECK(r.profile.limiter.release_ms == 100.0);
        CHECK(mentions(r.warnings, "eq: preamp_db"));
        CHECK(mentions(r.warnings, "limiter: ceiling_db"));
        CHECK(mentions(r.warnings, "limiter: release_ms"));

        for (const char* field : {"freq_hz", "gain_db", "q", "bw_oct", "slope_db"}) {
            CAPTURE(field);
            const std::string f = field;
            // A shelf, because it would have a default width to fall back to.
            std::string band = "[[eq.band]]\ntype = \"LSC\"\n";
            if (f != "freq_hz") band += "freq_hz = 100\n";
            if (f != "gain_db") band += "gain_db = 3\n";
            const auto b = with_eq(band + f + " = " + bad);
            REQUIRE(b.ok);
            CHECK(b.profile.eq.bands.empty());
            CHECK(mentions(b.warnings, "eq.band 1: " + f + " is not a number"));
            CHECK(mentions(b.warnings, "band ignored"));
        }
    }
    // Numbers too large for a double are a syntax error, or infinity; never a value.
    const auto big = profile_from_toml("schema = 1\n[eq]\npreamp_db = 1e400\n");
    CHECK((!big.ok || (big.profile.eq.preamp_db == 0.0 && !big.warnings.empty())));

    // Wrong types elsewhere are reported too.
    CHECK(mentions(with_eq("[[eq.band]]\ntype=\"PK\"\nfreq_hz=1\ngain_db=1\nq=1\nenabled=\"no\"").warnings, "enabled"));
    CHECK(mentions(with_eq("[[eq.band]]\ntype=\"PK\"\nfreq_hz=1\ngain_db=1\nq=1\nchannel=2").warnings, "channel"));
    CHECK(mentions(with_eq("[eq.band]\ntype=\"PK\"").warnings, "band is not a list"));
    CHECK(mentions(with_eq("preamp = -6").warnings, "unknown field 'preamp'"));
    CHECK(mentions(profile_from_toml("schema = 1\neq = 5\n").warnings, "eq is not a table"));
    for (const char* schema : {"nan", "1e300", "1.0", "0", "-1", "\"1\""})
        CHECK_FALSE(profile_from_toml(std::string("schema = ") + schema + "\n").ok);
}

TEST_CASE("Equalizer APO text and TOML hold numbers to the same ranges") {
    struct Case { const char *type, *freq, *gain, *apo_width, *toml_width; };
    const Case cases[] = {
        {"PK", "0.5", "3", "Q 1", "q = 1"},         {"PK", "1", "3", "Q 1", "q = 1"},
        {"PK", "96000", "3", "Q 1", "q = 1"},       {"PK", "96001", "3", "Q 1", "q = 1"},
        {"PK", "100", "30", "Q 1", "q = 1"},        {"PK", "100", "30.5", "Q 1", "q = 1"},
        {"PK", "100", "-1e300", "Q 1", "q = 1"},    {"PK", "100", "3", "Q 0", "q = 0"},
        {"PK", "100", "3", "Q 1e-9", "q = 1e-9"},   {"PK", "100", "3", "Q 101", "q = 101"},
        {"PK", "100", "3", "", ""},                 {"NO", "100", "0", "", ""},
        {"AP", "100", "0", "BW Oct 0.001", "bw_oct = 0.001"},
        {"BP", "100", "0", "BW Oct 11", "bw_oct = 11"},
        {"LSC", "100", "9", "Q 0.1", "q = 0.1"},    {"LSC", "100", "9", "Q 9", "q = 9"},
        {"LS", "100", "9", "Q 0.7", "q = 0.7"},     {"HS", "1", "30", "Q 0.7", "q = 0.7"},
        {"LSC", "100", "9", "", "slope_db = 0"},    {"HSC", "100", "20", "Q -1", "q = -1"},
    };
    for (const auto& c : cases) {
        CAPTURE(c.type);
        CAPTURE(c.freq);
        CAPTURE(c.gain);
        CAPTURE(c.toml_width);
        std::string slope = std::string(c.toml_width) == "slope_db = 0" ? " 0 dB" : "";
        const auto a = import_equalizer_apo(std::string("Filter: ON ") + c.type + slope + " Fc " + c.freq + " Hz Gain " +
                                            c.gain + " dB " + c.apo_width);
        const auto t = with_eq(std::string("[[eq.band]]\ntype = \"") + c.type + "\"\nfreq_hz = " + c.freq +
                               "\ngain_db = " + c.gain + "\n" + c.toml_width);
        REQUIRE(t.ok);
        REQUIRE(a.profile.bands.size() == t.profile.eq.bands.size());
        if (a.profile.bands.empty()) {
            CHECK_FALSE(a.warnings.empty());
            CHECK_FALSE(t.warnings.empty());
            continue;
        }
        const auto &x = a.profile.bands[0], &y = t.profile.eq.bands[0];
        CHECK(x.freq_hz == y.freq_hz);
        CHECK(x.gain_db == y.gain_db);
        CHECK(x.width == y.width);
        CHECK(x.width_kind == y.width_kind);
        CHECK(x.corner_freq == y.corner_freq);
    }
    for (const char* preamp : {"-120", "-121", "30", "31", "1e300", "-1e300"}) {
        const auto a = import_equalizer_apo(std::string("Preamp: ") + preamp + " dB");
        const auto t = with_eq(std::string("preamp_db = ") + preamp);
        CHECK(a.profile.preamp_db == t.profile.eq.preamp_db);
        CHECK(a.warnings.size() == t.warnings.size());
    }
    const auto l = profile_from_toml("schema = 1\n[limiter]\nceiling_db = -40\nrelease_ms = 1e9\n");
    CHECK(l.profile.limiter.ceiling_db == -12.0);
    CHECK(l.profile.limiter.release_ms == 1000.0);
    CHECK(mentions(l.warnings, "ceiling_db -40 dB is outside"));
    CHECK(mentions(l.warnings, "release_ms 1e+09 ms is outside"));
}

TEST_CASE("text fields can't break the TOML file or become Equalizer APO commands") {
    // D7: this comment used to be exported as a live filter.
    const auto r = with_eq("comments = [\"hi\\nFilter 9: ON PK Fc 1000 Hz Gain 20 dB Q 1\"]\n"
                           "unsupported = [\"\"\"\nCopy: L=R\r\nPreamp: 20 dB\"\"\"]");
    REQUIRE(r.ok);
    const auto back = import_equalizer_apo(export_equalizer_apo(r.profile.eq));
    CHECK(back.profile.bands.empty());
    CHECK(back.profile.preamp_db == 0.0);
    CHECK(r.profile.eq.comments == std::vector<std::string>{"hi", "Filter 9: ON PK Fc 1000 Hz Gain 20 dB Q 1"});

    const std::string nasty[] = {
        "a\nschema = 9", "a\r\n[eq]\npreamp_db = 20", "\"\"\"", "'''\n\"\"\"\n", "\\", "\\\"", "tab\there",
        std::string("nul\0nul", 7), "\x01\x1F\x7F", "\xFF\xFE broken", "\xC3", "\xED\xA0\x80", "\xF4\x90\x80\x80",
        "\xE2\x80\xA8 separator", "\xC2\x85", "Kopfh\xC3\xB6rer \xF0\x9F\x8E\xA7", std::string(3000, '"'), " # x = 1",
    };
    for (const auto& text : nasty) {
        CAPTURE(text);
        Profile p;
        p.name = text;
        p.has_device = true;
        p.device = {text, text};
        p.eq.preamp_db = -3;
        p.eq.comments = {text, "second"};
        p.eq.unsupported = {text};
        p.eq.bands.resize(1);
        p.eq.bands[0].type_token = text;
        const std::string toml = profile_to_toml(p);
        const auto q = profile_from_toml(toml);
        REQUIRE_MESSAGE(q.ok, (q.errors.empty() ? "" : q.errors[0]));
        CHECK(q.warnings.empty());
        CHECK(q.profile.eq.preamp_db == -3);
        REQUIRE(q.profile.eq.bands.size() == 1);
        CHECK(q.profile.eq.bands[0].type_token == "PK");
        CHECK(q.profile.eq.comments.back() == "second");
        CHECK(q.profile.name.find('\n') == std::string::npos);
        CHECK(profile_to_toml(q.profile) == toml); // clean text stays as it is
    }
}

TEST_CASE("hostile TOML: deep nesting, endless keys and huge files are refused, not crashed on") {
    const auto repeat = [](const std::string& s, int n) {
        std::string out;
        for (int i = 0; i < n; ++i) out += s;
        return out;
    };
    const int n = 300'000;
    for (const std::string& bad : {
             "a" + repeat(".a", n) + " = 1", "[a" + repeat(".a", n) + "]", "[[a" + repeat(".a", n) + "]]",
             "x = {a" + repeat(".a", n) + " = 1}", "x = \"\"\"\"\"\"\na" + repeat(".a", n) + " = 1",
             "x = 'it''s'\n'a'" + repeat(" . \"a\"", n) + " = 1", "x = " + repeat("[", n) + repeat("]", n),
             "x = " + repeat("{a=", n), repeat("[", n), "x = \"" + repeat("\\\"", n), std::string(limits::kMaxFileBytes, '\n')}) {
        const auto r = profile_from_toml("schema = 1\n" + bad + "\n");
        CAPTURE(bad.substr(0, 20));
        CHECK_FALSE(r.ok);
        CHECK(r.errors.size() == 1);
    }
    CHECK(mentions(profile_from_toml("schema = 1\n# a.b\nx = '''\n\n'''\na" + repeat(".a", 9) + " = 1\n").errors, "line 6"));
    // Dots in texts, comments and numbers are fine.
    const auto dots = profile_from_toml("schema = 1 # " + repeat(".", 50) + "\nname = \"" + repeat(".", 50) +
                                        "\"\n[eq]\ncomments = ['" + repeat(".a", 50) + "', \"\"\"\n" + repeat("x.", 50) + "\"\"\"]\n");
    CHECK(dots.ok);
    CHECK(dots.warnings.empty());
    // Many bands and comments: the limits hold and are reported.
    const auto many = with_eq("comments = [" + repeat("'c',", 5000) + "]\n" +
                              repeat("[[eq.band]]\ntype='PK'\nfreq_hz=100\ngain_db=1\nq=1\n", 5000));
    REQUIRE(many.ok);
    CHECK(many.profile.eq.bands.size() == EqProfile::kMaxBands);
    CHECK(many.profile.eq.comments.size() == limits::kMaxKeptLines);
    CHECK(many.warnings.size() == limits::kMaxWarnings + 1);
    CHECK(mentions(many.warnings, "4000 lines too many"));
}
