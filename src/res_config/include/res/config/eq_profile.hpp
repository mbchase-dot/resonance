#pragma once
// Parametric EQ profile model and Equalizer APO / AutoEQ text import and export (UI-2).
//
// The model keeps each filter the way the file wrote it (type token, Q vs bandwidth vs
// shelf slope, corner vs centre frequency), so export(import(text)) loses none of the
// supported fields. to_filter_spec() turns a band into the engine's FilterSpec with the
// same response Equalizer APO would produce at that sample rate.
//
// Supported: Preamp, Filter (PK/PEQ/Modal, LP/LPQ, HP/HPQ, BP, LS/HS, LSC/HSC with Q or
// "x dB" slope, "LS 6dB"/"LS 12dB" corner shelves, NO, AP), ON/OFF, Channel: L / R / all,
// Device: all, and Room EQ Wizard's file header and empty "None" filters.
// Everything else is kept as text, reported as a warning, and written back as a comment:
//  - GraphicEQ, Include, Delay, Copy, Convolution, Eval, IIR filters, formulas in `...`;
//  - filters for channels other than left and right, and preamps for one channel;
//  - everything between If and EndIf;
//  - Device: the first device's lines are applied, lines for any other device are not, and
//    none below a Device line without a name (it matches no device);
//  - Stage: lines for recording devices are not applied;
//  - commands, filter names and words like "Fc" with other capital or small letters than here:
//    Equalizer APO ignores them, so applying them would change the sound.
//
// Files come from the internet, so any bytes are safe to import. Value ranges and size
// limits are in limits.hpp. A line that can't be used never falls back to a default: it is
// left out and reported with its line number.

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "res/dsp/biquad.hpp"

namespace res::config {

enum class WidthKind : std::uint8_t {
    Default,       // no width given: the type's Equalizer APO default
    Q,             // "Q 0.707" (for shelves: the shelf Q, converted to slope S at design time)
    BandwidthOct,  // "BW Oct 0.167" (peak, band-pass, notch, all-pass)
    ShelfSlopeDb,  // "LSC 10.8 dB" / "LS 6dB": shelf slope in dB per octave (12 = S of 1)
};

enum class ChannelTarget : std::uint8_t { All, Left, Right };

struct EqBand {
    dsp::FilterType type = dsp::FilterType::Peak;
    std::string type_token = "PK";  // as written: PK, PEQ, Modal, LSC, LS, HPQ, ...
    bool enabled = true;
    double freq_hz = 1000.0;
    double gain_db = 0.0;
    WidthKind width_kind = WidthKind::Q;
    double width = 0.7071;          // meaning depends on width_kind
    bool corner_freq = false;       // LS/HS (not LSC/HSC) with a width: frequency is the corner
    ChannelTarget channel = ChannelTarget::All;
};

struct EqProfile {
    double preamp_db = 0.0;
    std::vector<EqBand> bands;      // at most kMaxBands
    std::vector<std::string> comments;     // comment lines, without the leading '#'
    std::vector<std::string> unsupported;  // lines we keep but don't apply

    static constexpr std::size_t kMaxBands = 32;
    bool uses_channels() const noexcept;   // any band targets Left or Right only
};

struct ImportResult {
    bool ok = true;                        // false: nothing was imported (file too large)
    EqProfile profile;
    std::vector<std::string> warnings;     // one line each, for the UI
};

// Parses Equalizer APO config text (also AutoEQ "ParametricEQ.txt" and REW "Generic"
// exports, which use the same syntax). UTF-8 or UTF-16 with a byte order mark; lines that
// aren't valid UTF-8 are read as Western Windows text. Never throws on bad input; bad lines
// become warnings.
ImportResult import_equalizer_apo(std::string_view text);

// Writes Equalizer APO config text that Equalizer APO and import_equalizer_apo both read.
// Text fields can't add lines: line breaks in them start a new comment line.
std::string export_equalizer_apo(const EqProfile& profile);

// Looks up an Equalizer APO filter name (any case). On success sets type and the
// canonical spelling (e.g. "lsc" -> "LSC").
bool filter_type_from_token(std::string_view token, dsp::FilterType& type, std::string& canonical);

// Steepest slope a shelf with this gain can have, in dB per octave (see limits.hpp).
double shelf_max_slope_db(double gain_db) noexcept;

// Engine filter for one band at a sample rate, matching Equalizer APO's response.
dsp::FilterSpec to_filter_spec(const EqBand& band, double sample_rate) noexcept;

} // namespace res::config
