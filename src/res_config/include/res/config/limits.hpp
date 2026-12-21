#pragma once
// Value ranges and size limits for everything read from a file (UI-2). Both importers
// (Equalizer APO text and profile TOML) use these same numbers.
//
// Rules, the same in both:
//  - NaN, infinity, and text that isn't a number are never accepted.
//  - A frequency or a width (Q, bandwidth, slope) of zero or less, or a frequency above its
//    range, makes the band unusable: it is left out, with a warning. (Moving a filter from
//    above the audible range down into it would be heard.)
//  - Any other number outside its range is moved to the nearest end, with a warning.

#include <cstddef>

namespace res::config::limits {

inline constexpr double kFreqMinHz = 1.0;        // also for the centre of a corner shelf
inline constexpr double kFreqMaxHz = 96000.0;    // half of 192 kHz, our highest sample rate
inline constexpr double kGainMaxDb = 30.0;       // each band: -30 to +30 dB
inline constexpr double kPreampMinDb = -120.0;   // -120 is used in the wild as "mute"
inline constexpr double kPreampMaxDb = 30.0;
inline constexpr double kQMin = 0.025;           // the engine's own lower limit
inline constexpr double kQMax = 100.0;
inline constexpr double kBandwidthMinOct = 0.01;
inline constexpr double kBandwidthMaxOct = 10.0; // the FBQ2496's widest
// Shelves. Inside these ranges the engine's shelf is exact at every gain. The steepest
// slope depends on the gain: shelf_max_slope_db() gives the slope that equals kShelfQMax.
// Just past it the shelf has no stable solution.
inline constexpr double kShelfQMin = 0.16;
inline constexpr double kShelfQMax = 5.0;
inline constexpr double kShelfSlopeMinDb = 0.6;  // dB per octave
inline constexpr double kCeilingMinDb = -12.0;
inline constexpr double kCeilingMaxDb = 0.0;
inline constexpr double kReleaseMinMs = 10.0;
inline constexpr double kReleaseMaxMs = 1000.0;

inline constexpr std::size_t kMaxFileBytes = 4u * 1024 * 1024;  // larger files are refused whole
inline constexpr std::size_t kMaxLineBytes = 64u * 1024;        // Equalizer APO text: longer lines are skipped
inline constexpr std::size_t kMaxKeptLines = 1000;              // comments, and again unsupported lines
inline constexpr std::size_t kMaxKeptBytes = 512u * 1024;       // same, total text of each list
inline constexpr std::size_t kMaxNameBytes = 1024;              // profile name, device id and device name
inline constexpr std::size_t kMaxWarnings = 200;                // then one line saying how many more

} // namespace res::config::limits
