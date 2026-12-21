#pragma once
// A Resonance profile and its TOML file format (UI-2, architecture section 2 "Config").
//
// One human-readable .toml file per profile. Example:
//
//   schema = 1
//   name = "HD 650 (AutoEQ)"
//
//   [device]                       # optional: auto-switch to this profile for a device
//   endpoint_id = "{0.0.0.00000000}.{...}"
//   friendly_name = "Headphones (MOONRIVER 3)"
//
//   [eq]
//   preamp_db = -6.1
//   comments = ["Imported from AutoEQ"]
//   unsupported = []               # Equalizer APO lines we keep but don't apply
//
//   [[eq.band]]
//   type = "LSC"                   # Equalizer APO filter name
//   freq_hz = 105.0
//   gain_db = 6.4
//   q = 0.7                        # or bw_oct = ..., or slope_db = ...; none = type default
//   enabled = true                 # optional, default true
//   channel = "all"                # optional: all, L, R
//   corner = false                 # optional
//
//   [limiter]
//   enabled = true
//   ceiling_db = -1.0
//   release_ms = 100.0
//
// Value ranges and size limits are in limits.hpp, the same as for Equalizer APO import.
// A field with the wrong type or a number that isn't finite is reported and not used, and
// a text field is always one line: line breaks become spaces (in names) or a new entry (in
// comments and unsupported).
//
// The engine never parses this: the tray compiles it into a binary snapshot.

#include <string>
#include <string_view>
#include <vector>

#include "res/config/device_key.hpp"
#include "res/config/eq_profile.hpp"

namespace res::config {

struct LimiterSettings {
    bool enabled = true;
    double ceiling_db = -1.0;
    double release_ms = 100.0;
};

struct Profile {
    static constexpr int kSchema = 1;
    std::string name = "Default";
    bool has_device = false;
    DeviceKey device;
    EqProfile eq;
    LimiterSettings limiter;
};

struct ProfileParse {
    bool ok = false;
    Profile profile;
    std::vector<std::string> errors;    // fatal: file not loaded
    std::vector<std::string> warnings;  // loaded, but something was ignored or clamped
};

std::string profile_to_toml(const Profile& p);
ProfileParse profile_from_toml(std::string_view text);

} // namespace res::config
