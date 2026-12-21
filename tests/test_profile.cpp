// UI-2 part 2: profile TOML format.
#include <string>

#include <doctest/doctest.h>

#include "res/config/profile.hpp"

using namespace res::config;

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
    CHECK(r.warnings.size() == 3); // unknown type, peak without q, gain clamped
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
