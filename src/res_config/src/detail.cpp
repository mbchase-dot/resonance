#include "detail.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>

#include "res/config/limits.hpp"

namespace res::config::detail {

using dsp::FilterType;

namespace {

char lower_char(char c) noexcept { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; }

// C0 and C1 controls, DEL, and the Unicode line and paragraph separators.
bool is_control(char32_t cp) noexcept {
    return cp < 0x20 || (cp >= 0x7F && cp < 0xA0) || cp == 0x2028 || cp == 0x2029;
}

// A corner-frequency shelf is centred away from its stated frequency, further with more
// gain and less slope. The centre follows the same rule as any other frequency: too high and
// the shelf can't be used, too low and it moves up to kFreqMinHz. The shelf is then given by
// its centre, because the corner that belongs to this centre can be too high.
bool check_centre(EqBand& b, std::string& problem, std::vector<std::string>& notes) {
    if (!b.corner_freq) return true;
    const double centre = to_filter_spec(b, 192000.0).freq_hz;
    const std::string where = "with this gain and slope the shelf's centre is at " + short_number(centre) + " Hz, ";
    if (centre > limits::kFreqMaxHz) {
        problem = where + "above " + short_number(limits::kFreqMaxHz) + " Hz";
        return false;
    }
    if (centre < limits::kFreqMinHz) {
        notes.push_back(where + "below " + short_number(limits::kFreqMinHz) + " Hz; it was moved there");
        b.freq_hz = limits::kFreqMinHz;
        b.corner_freq = false;
    }
    return true;
}

} // namespace

bool is_shelf(FilterType t) noexcept { return t == FilterType::LowShelf || t == FilterType::HighShelf; }
bool has_gain(FilterType t) noexcept { return t == FilterType::Peak || is_shelf(t); }

std::string_view trim(std::string_view s) noexcept {
    const auto b = s.find_first_not_of(" \t\r\n");
    if (b == std::string_view::npos) return {};
    const auto e = s.find_last_not_of(" \t\r\n");
    return s.substr(b, e - b + 1);
}

std::string lower(std::string_view s) {
    std::string out(s);
    for (auto& c : out) c = lower_char(c);
    return out;
}

bool iequals(std::string_view a, std::string_view b) noexcept {
    return a.size() == b.size() &&
           std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) { return lower_char(x) == lower_char(y); });
}

std::size_t decode_utf8(std::string_view s, char32_t& cp) noexcept {
    if (s.empty()) return 0;
    const auto byte = [&](std::size_t i) { return static_cast<unsigned char>(s[i]); };
    const unsigned lead = byte(0);
    if (lead < 0x80) { cp = lead; return 1; }
    std::size_t len = 0;
    char32_t min = 0;
    if (lead >= 0xC2 && lead < 0xE0) { len = 2; min = 0x80; cp = lead & 0x1Fu; }
    else if (lead >= 0xE0 && lead < 0xF0) { len = 3; min = 0x800; cp = lead & 0x0Fu; }
    else if (lead >= 0xF0 && lead < 0xF5) { len = 4; min = 0x10000; cp = lead & 0x07u; }
    if (len == 0 || s.size() < len) return 0;
    for (std::size_t i = 1; i < len; ++i) {
        if ((byte(i) & 0xC0u) != 0x80u) return 0;
        cp = (cp << 6) | (byte(i) & 0x3Fu);
    }
    if (cp < min || cp > 0x10FFFF || (cp >= 0xD800 && cp < 0xE000)) return 0;
    return len;
}

void append_utf8(std::string& out, char32_t cp) {
    const auto put = [&](char32_t v) { out += static_cast<char>(static_cast<unsigned char>(v)); };
    if (cp < 0x80) {
        put(cp);
    } else if (cp < 0x800) {
        put(0xC0 | (cp >> 6));
        put(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        put(0xE0 | (cp >> 12));
        put(0x80 | ((cp >> 6) & 0x3F));
        put(0x80 | (cp & 0x3F));
    } else {
        put(0xF0 | (cp >> 18));
        put(0x80 | ((cp >> 12) & 0x3F));
        put(0x80 | ((cp >> 6) & 0x3F));
        put(0x80 | (cp & 0x3F));
    }
}

std::size_t valid_utf8_length(std::string_view s) noexcept {
    char32_t cp = 0;
    std::size_t at = 0;
    while (const auto n = decode_utf8(s.substr(at), cp)) at += n;
    return at;
}

std::string clean_line(std::string_view s, std::size_t max_bytes) {
    std::string out;
    out.reserve(std::min(s.size(), max_bytes));
    std::string piece;
    while (!s.empty()) {
        char32_t cp = 0;
        std::size_t n = decode_utf8(s, cp);
        if (n == 0) { cp = 0xFFFD; n = 1; }
        else if (cp != '\t' && is_control(cp)) cp = ' ';
        piece.clear();
        append_utf8(piece, cp);
        if (out.size() + piece.size() > max_bytes) break;
        out += piece;
        s.remove_prefix(n);
    }
    return out;
}

std::string quoted(std::string_view s) {
    constexpr std::size_t kMax = 48;
    const std::string_view t = trim(s);
    return "'" + clean_line(t, kMax) + (t.size() > kMax ? "...'" : "'");
}

std::string number_text(double v) {
    char buf[64];
    // Plain digits for everyday sizes ("100000", not "1e+05"); exponents for the rest.
    const double a = std::abs(v);
    const bool plain = v == 0.0 || (a >= 1e-4 && a < 1e9);
    const auto r = plain ? std::to_chars(buf, buf + sizeof buf, v, std::chars_format::fixed)
                         : std::to_chars(buf, buf + sizeof buf, v);
    return r.ec == std::errc{} ? std::string(buf, r.ptr) : std::string("0");
}

std::string short_number(double v) {
    char buf[32];
    const auto r = std::to_chars(buf, buf + sizeof buf, v, std::chars_format::general, 6);
    return r.ec == std::errc{} ? std::string(buf, r.ptr) : std::string("?");
}

void LineKeeper::add(std::string_view text) {
    do {
        const auto br = text.find_first_of("\r\n");
        const std::string line(trim(clean_line(text.substr(0, br), limits::kMaxLineBytes)));
        if (br == std::string_view::npos) text = {};
        else text.remove_prefix(br + (text.substr(br, 2) == "\r\n" ? 2 : 1));
        if (out_.size() >= limits::kMaxKeptLines || bytes_ + line.size() > limits::kMaxKeptBytes) {
            ++dropped_;
            continue;
        }
        bytes_ += line.size();
        out_.push_back(line);
    } while (!text.empty());
}

void Warnings::add(std::string text) {
    if (out_.size() < limits::kMaxWarnings) out_.push_back(std::move(text));
    else ++hidden_;
}

void Warnings::finish() {
    if (hidden_ > 0) out_.push_back("and " + std::to_string(hidden_) + " more problems like these, not shown");
    hidden_ = 0;
}

bool clamp_to(double& v, double lo, double hi) noexcept {
    const double c = std::clamp(v, lo, hi);
    const bool moved = c != v;
    v = c;
    return moved;
}

std::string clamp_note(std::string_view what, double from, double lo, double hi, double to, std::string_view unit) {
    const std::string u(unit);
    return std::string(what) + " " + short_number(from) + u + " is outside " + short_number(lo) + " to " +
           short_number(hi) + u + ", using " + short_number(to) + u;
}

bool check_band(EqBand& b, std::string& problem, std::vector<std::string>& notes) {
    using namespace limits;
    if (!std::isfinite(b.freq_hz)) { problem = "the frequency is not a number"; return false; }
    const double f = b.freq_hz;
    if (f <= 0 || f > kFreqMaxHz) {
        problem = "frequency " + short_number(f) + " Hz is outside " + short_number(kFreqMinHz) + " to " +
                  short_number(kFreqMaxHz) + " Hz";
        return false;
    }
    if (clamp_to(b.freq_hz, kFreqMinHz, kFreqMaxHz))
        notes.push_back(clamp_note("frequency", f, kFreqMinHz, kFreqMaxHz, b.freq_hz, " Hz"));

    if (has_gain(b.type)) {
        if (!std::isfinite(b.gain_db)) { problem = "the gain is not a number"; return false; }
        const double g = b.gain_db;
        if (clamp_to(b.gain_db, -kGainMaxDb, kGainMaxDb))
            notes.push_back(clamp_note("gain", g, -kGainMaxDb, kGainMaxDb, b.gain_db, " dB"));
    } else {
        b.gain_db = 0.0;
    }

    const bool shelf = is_shelf(b.type);
    b.corner_freq = b.corner_freq && shelf;
    if (b.width_kind == WidthKind::Default) {
        if (b.type == FilterType::Peak || b.type == FilterType::AllPass) {
            problem = "it needs a Q or a bandwidth";
            return false;
        }
        b.width = 0.0;
        return check_centre(b, problem, notes);
    }
    const char* what = "Q";
    const char* unit = "";
    double lo = shelf ? kShelfQMin : kQMin;
    double hi = shelf ? kShelfQMax : kQMax;
    if (b.width_kind == WidthKind::BandwidthOct) {
        what = "bandwidth";
        unit = " octaves";
        lo = kBandwidthMinOct;
        hi = kBandwidthMaxOct;
        if (shelf) { problem = "a shelf can't have a bandwidth"; return false; }
    } else if (b.width_kind == WidthKind::ShelfSlopeDb) {
        what = "slope";
        unit = " dB per octave";
        if (!shelf) { problem = "only a shelf can have a slope"; return false; }
        lo = kShelfSlopeMinDb;
        hi = shelf_max_slope_db(b.gain_db);
    }
    if (!std::isfinite(b.width) || b.width <= 0) {
        problem = std::string("the ") + what + " must be a number above 0";
        return false;
    }
    const double w = b.width;
    if (clamp_to(b.width, lo, hi)) notes.push_back(clamp_note(what, w, lo, hi, b.width, unit));
    return check_centre(b, problem, notes);
}

std::string canonical_token(const EqBand& b) {
    FilterType type{};
    std::string token;
    if (filter_type_from_token(b.type_token, type, token) && type == b.type) return token;
    switch (b.type) {
    case FilterType::Peak: return "PK";
    case FilterType::LowShelf: return "LSC";
    case FilterType::HighShelf: return "HSC";
    case FilterType::LowPass: return "LPQ";
    case FilterType::HighPass: return "HPQ";
    case FilterType::Notch: return "NO";
    case FilterType::BandPass: return "BP";
    case FilterType::AllPass: return "AP";
    }
    return "PK";
}

} // namespace res::config::detail
