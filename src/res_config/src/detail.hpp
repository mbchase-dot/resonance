#pragma once
// Shared by the two importers and exporters: text cleaning, number formatting, the band
// check, and a warning list that can't grow without limit.

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "res/config/eq_profile.hpp"

namespace res::config::detail {

bool is_shelf(dsp::FilterType t) noexcept;
bool has_gain(dsp::FilterType t) noexcept;

std::string_view trim(std::string_view s) noexcept;                 // ASCII white space
std::string lower(std::string_view s);                              // ASCII only
bool iequals(std::string_view a, std::string_view b) noexcept;      // ASCII only

// Reads one UTF-8 code point at the start of s. Returns its length, 0 if s is empty or
// doesn't start with valid UTF-8 (overlong forms and surrogates are invalid).
std::size_t decode_utf8(std::string_view s, char32_t& cp) noexcept;
void append_utf8(std::string& out, char32_t cp);
std::size_t valid_utf8_length(std::string_view s) noexcept;       // up to the first invalid byte

// One line of valid UTF-8, at most max_bytes: control characters and line breaks become
// spaces, invalid bytes become U+FFFD. Tabs stay.
std::string clean_line(std::string_view s, std::size_t max_bytes);

// Text from the file for use inside a message: cleaned, shortened, in quotes.
std::string quoted(std::string_view s);

// Shortest text that reads back as the same double.
std::string number_text(double v);

// Up to 6 digits, for messages.
std::string short_number(double v);

// Keeps lines of text up to limits::kMaxKeptLines and kMaxKeptBytes. Text with line breaks
// is split, so every entry is a single line.
class LineKeeper {
public:
    explicit LineKeeper(std::vector<std::string>& out) : out_(out) {}
    void add(std::string_view text);
    std::size_t dropped() const noexcept { return dropped_; }

private:
    std::vector<std::string>& out_;
    std::size_t bytes_ = 0;
    std::size_t dropped_ = 0;
};

// Collects warnings up to limits::kMaxWarnings; finish() adds how many were left out.
class Warnings {
public:
    explicit Warnings(std::vector<std::string>& out) : out_(out) {}
    void add(std::string text);
    void finish();

private:
    std::vector<std::string>& out_;
    std::size_t hidden_ = 0;
};

// Checks a band against limits.hpp. Returns false with `problem` set if it can't be used.
// Otherwise moves numbers into range and adds one note for each one it moved.
bool check_band(EqBand& b, std::string& problem, std::vector<std::string>& notes);

// Moves v into [lo, hi]. Returns true if it had to move. v must be finite.
bool clamp_to(double& v, double lo, double hi) noexcept;

// "<what> 40 dB is outside -30 to 30 dB, using 30 dB"
std::string clamp_note(std::string_view what, double from, double lo, double hi, double to, std::string_view unit);

// The canonical filter name for a band: its own if it fits the type, else the type's usual one.
std::string canonical_token(const EqBand& b);

} // namespace res::config::detail
