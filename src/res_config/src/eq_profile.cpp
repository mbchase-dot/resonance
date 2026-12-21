#include "res/config/eq_profile.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <numbers>
#include <optional>

#include "detail.hpp"
#include "res/config/limits.hpp"

namespace res::config {

using dsp::FilterType;
using namespace detail;

namespace {

struct TypeInfo {
    const char* token;
    FilterType type;
};
// Equalizer APO's filter names (case-sensitive there; we accept any case on import).
constexpr TypeInfo kTypes[] = {
    {"PK", FilterType::Peak},       {"PEQ", FilterType::Peak},      {"Modal", FilterType::Peak},
    {"LP", FilterType::LowPass},    {"LPQ", FilterType::LowPass},   {"HP", FilterType::HighPass},
    {"HPQ", FilterType::HighPass},  {"BP", FilterType::BandPass},   {"LS", FilterType::LowShelf},
    {"HS", FilterType::HighShelf},  {"LSC", FilterType::LowShelf},  {"HSC", FilterType::HighShelf},
    {"NO", FilterType::Notch},      {"AP", FilterType::AllPass},
};

constexpr double kDefaultShelfSlopeDb = 10.8; // Equalizer APO's shelf when no width is given (S = 0.9)
constexpr std::string_view kNbsp = "\xC2\xA0"; // no-break space, a thousands separator in some locales

// Several lines with the same harmless oddity become one warning.
struct Tally {
    std::size_t count = 0;
    std::size_t first_line = 0;
    std::string example;

    void add(std::size_t line, std::string text = {}) {
        if (count++ > 0) return;
        first_line = line;
        example = std::move(text);
    }
    std::string more() const { return count > 1 ? " (and " + std::to_string(count - 1) + " more like it)" : ""; }
};

// Reads one line from left to right, without recursion or backtracking, so the time and
// stack it needs don't depend on what is in the line.
class Scanner {
public:
    explicit Scanner(std::string_view s) : s_(s) {}

    bool at_end() {
        skip_space();
        return s_.empty();
    }
    // The letters that come next, possibly none.
    std::string_view word() {
        skip_space();
        std::size_t n = 0;
        while (n < s_.size() && ((s_[n] >= 'a' && s_[n] <= 'z') || (s_[n] >= 'A' && s_[n] <= 'Z'))) ++n;
        return take(n);
    }
    // Skips `text` (any case) if it comes next.
    bool accept(std::string_view text) {
        skip_space();
        if (!iequals(s_.substr(0, text.size()), text)) return false;
        s_.remove_prefix(text.size());
        return true;
    }
    // Everything up to the next space.
    std::string_view token() {
        skip_space();
        std::size_t n = 0;
        while (n < s_.size() && s_[n] != ' ' && s_[n] != '\t') ++n;
        return take(n);
    }
    // Next token, without moving past it.
    std::string_view peek() const { return Scanner(*this).token(); }

    // A decimal number with a point or a comma. Moves only on success.
    std::optional<double> number() { return read_number(nullptr); }

    // A frequency. Equalizer APO's reading of Room EQ Wizard files: a no-break space between
    // digits, or a point or comma before exactly three final digits, is a thousands
    // separator ("8.000 Hz" is 8000 Hz). Sets `thousands` if the second rule was used.
    std::optional<double> frequency(bool& thousands) { return read_number(&thousands); }

private:
    static bool is_digit(char c) { return c >= '0' && c <= '9'; }
    static bool is_number_char(char c) {
        return is_digit(c) || c == '+' || c == '-' || c == '.' || c == ',' || c == 'e' || c == 'E';
    }
    void skip_space() {
        for (;;) {
            if (!s_.empty() && (s_.front() == ' ' || s_.front() == '\t')) s_.remove_prefix(1);
            else if (s_.substr(0, kNbsp.size()) == kNbsp) s_.remove_prefix(kNbsp.size());
            else return;
        }
    }
    std::string_view take(std::size_t n) {
        const auto t = s_.substr(0, n);
        s_.remove_prefix(n);
        return t;
    }

    std::optional<double> read_number(bool* thousands) {
        constexpr std::size_t kMaxDigits = 64; // longer than any double needs
        skip_space();
        std::string text;
        std::size_t n = 0;
        while (n < s_.size() && text.size() <= kMaxDigits) {
            if (is_number_char(s_[n])) {
                text += s_[n] == ',' ? '.' : s_[n];
                ++n;
            } else if (thousands && n > 0 && is_digit(s_[n - 1]) && s_.substr(n, kNbsp.size()) == kNbsp &&
                       n + kNbsp.size() < s_.size() && is_digit(s_[n + kNbsp.size()])) {
                n += kNbsp.size();
            } else {
                break;
            }
        }
        if (text.empty() || text.size() > kMaxDigits) return std::nullopt;

        bool dropped_point = false;
        if (thousands && text.size() >= 5 && text[text.size() - 4] == '.' &&
            text.find_first_of("eE") == std::string::npos) {
            text.erase(text.size() - 4, 1);
            dropped_point = true;
            if (text.find('.') != std::string::npos) return std::nullopt; // "1.234.567"
        }
        const char* first = text.data();
        const char* last = first + text.size();
        if (*first == '+') {
            ++first;
            if (first == last || !(is_digit(*first) || *first == '.')) return std::nullopt; // "+-5"
        }
        double v = 0.0;
        const auto [end, ec] = std::from_chars(first, last, v);
        if (ec != std::errc{} || end != last || !std::isfinite(v)) return std::nullopt;
        s_.remove_prefix(n);
        if (dropped_point) *thousands = true;
        return v;
    }

    std::string_view s_;
};

struct FilterLine {
    EqBand band;
    bool empty_slot = false;         // "ON None" / "OFF None": Room EQ Wizard's unused filters
    bool thousands = false;          // the frequency was read with a thousands separator
    std::string problem;             // not empty: the line can't be used
    std::vector<std::string> notes;  // used, but the user should know this
};

// Where the engine can't follow a filter at the lowest usual sample rate. Import is the
// moment to say so: the file may sound different from what it did in Equalizer APO.
void note_engine_limits(const EqBand& b, std::vector<std::string>& notes) {
    constexpr double kRate = 44100.0, kHighest = 0.49 * kRate; // the engine's own bound
    const auto spec = to_filter_spec(b, kRate);
    if (spec.freq_hz > kHighest)
        notes.push_back("this filter is centred at " + short_number(spec.freq_hz) + " Hz; on a 44.1 kHz device it moves to " +
                        short_number(kHighest) + " Hz");
    else if (b.width_kind == WidthKind::BandwidthOct && spec.q < limits::kQMin)
        notes.push_back("this bandwidth is too wide to reach in full at this frequency on a 44.1 kHz device");
}

// Parses the parameters of a "Filter" command. Like Equalizer APO, takes the parameters in
// any order and the first of each. Unlike it, a parameter that is there but can't be read
// makes the whole line unusable: falling back to a default would change the sound.
FilterLine parse_filter(std::string_view params) {
    FilterLine out;
    EqBand& b = out.band;
    Scanner in(params);
    const auto fail = [&](std::string why) {
        out.problem = std::move(why);
        return out;
    };

    const std::string_view state = in.word();
    if (!iequals(state, "on") && !iequals(state, "off")) return fail("expected ON or OFF after 'Filter'");
    b.enabled = iequals(state, "on");
    const std::string_view next = in.peek();
    const std::string_view name = in.word();
    if (iequals(name, "none")) {
        out.empty_slot = true;
        return out;
    }
    if (iequals(name, "iir")) return fail("filters given as coefficients (IIR) are not supported");
    if (!filter_type_from_token(name, b.type, b.type_token))
        return fail("filter type " + quoted(name.empty() ? next : name) + " is not supported");
    const bool shelf = is_shelf(b.type);

    std::optional<double> freq, gain, q, bandwidth, slope;
    // Stores a parameter the first time; later ones are only mentioned.
    const auto store = [&](std::optional<double>& to, double v, const char* what) {
        if (to) out.notes.push_back(std::string("a second ") + what + " was ignored, the first one counts");
        else to = v;
    };

    const auto bad = [&](const char* what) {
        return fail(std::string("the ") + what + " " + quoted(in.peek()) + " is not a number");
    };
    if (const auto v = in.number()) {
        if (!in.accept("dB")) return fail("expected dB after the shelf slope");
        slope = *v;
    } else if (shelf && !in.at_end()) {
        const std::string_view key = Scanner(in).word();
        if (!iequals(key, "Fc") && !iequals(key, "Gain") && !iequals(key, "Q") && !iequals(key, "BW")) return bad("slope");
    }
    std::string_view ignored;
    while (!in.at_end()) {
        const std::string_view here = in.peek();
        if (iequals(here, "T60")) { // Modal filters: a note about the room, not a filter setting
            in.accept("T60");
            in.accept("target");
            if (in.number()) in.accept("ms");
            continue;
        }
        const std::string_view key = in.word();
        if (iequals(key, "Fc")) {
            const auto v = in.frequency(out.thousands);
            if (!v) return bad("frequency");
            if (!in.accept("H") || !in.accept("z")) return fail("expected Hz after the frequency");
            store(freq, *v, "frequency");
        } else if (iequals(key, "Gain")) {
            const auto v = in.number();
            if (!v) return bad("gain");
            if (!in.accept("dB")) return fail("expected dB after the gain");
            store(gain, *v, "gain");
        } else if (iequals(key, "Q")) {
            const auto v = in.number();
            if (!v) return bad("Q");
            store(q, *v, "Q");
        } else if (iequals(key, "BW")) {
            if (!in.accept("Oct")) return fail("expected Oct after BW");
            const auto v = in.number();
            if (!v) return bad("bandwidth");
            store(bandwidth, *v, "bandwidth");
        } else {
            if (key.size() < here.size()) in.token(); // the rest of this word
            if (ignored.empty()) ignored = here;
        }
    }
    if (!freq) return fail("it has no frequency");
    b.freq_hz = *freq;
    if (has_gain(b.type)) {
        if (!gain) return fail("it has no gain");
        b.gain_db = *gain;
    } else if (gain && *gain != 0.0) {
        out.notes.push_back("the gain was ignored, " + b.type_token + " filters have none");
    }

    // Equalizer APO: a bandwidth counts before a Q, and on a shelf a slope does.
    b.width_kind = WidthKind::Default;
    b.width = 0.0;
    if (q) { b.width_kind = WidthKind::Q; b.width = *q; }
    if (shelf && slope) { b.width_kind = WidthKind::ShelfSlopeDb; b.width = *slope; }
    if (!shelf && bandwidth) { b.width_kind = WidthKind::BandwidthOct; b.width = *bandwidth; }
    if (shelf && bandwidth) out.notes.push_back("the bandwidth was ignored, shelves have none");
    if (!shelf && slope) out.notes.push_back("the slope was ignored, only shelves have one");
    if (q && b.width_kind != WidthKind::Q)
        out.notes.push_back(std::string("the Q was ignored, the ") + (shelf ? "slope" : "bandwidth") + " counts");
    // LS/HS without the C suffix and with an explicit width: the frequency is the shelf's
    // corner (Behringer DCX2496 convention), not its centre.
    b.corner_freq = shelf && b.width_kind != WidthKind::Default && b.type_token.back() != 'C';

    if (!ignored.empty()) out.notes.push_back(quoted(ignored) + " was not understood and was ignored");
    if (check_band(b, out.problem, out.notes)) note_engine_limits(b, out.notes);
    return out;
}

const char* channel_name(ChannelTarget c) {
    switch (c) {
    case ChannelTarget::Left: return "L";
    case ChannelTarget::Right: return "R";
    case ChannelTarget::All: break;
    }
    return "all";
}

// "L", "2", "L R", "all"... Nothing for sets with any other channel.
std::optional<ChannelTarget> parse_channels(std::string_view params) {
    bool left = false, right = false;
    Scanner in(params);
    while (!in.at_end()) {
        const auto w = in.token();
        if (iequals(w, "all")) return ChannelTarget::All;
        if (iequals(w, "L") || w == "1") left = true;
        else if (iequals(w, "R") || w == "2") right = true;
        else return std::nullopt;
    }
    if (left && right) return ChannelTarget::All;
    if (left) return ChannelTarget::Left;
    if (right) return ChannelTarget::Right;
    return std::nullopt;
}

// True if one of the patterns in "Device: a; b; ..." is "all", which matches every device.
bool matches_every_device(std::string_view patterns) {
    while (!patterns.empty()) {
        const auto semi = patterns.find(';');
        if (iequals(trim(patterns.substr(0, semi)), "all")) return true;
        if (semi == std::string_view::npos) break;
        patterns.remove_prefix(semi + 1);
    }
    return false;
}

// The header Room EQ Wizard writes above its filters. It says nothing about the sound.
bool is_rew_header(std::string_view line) {
    const auto starts = [&](std::string_view p) { return iequals(line.substr(0, p.size()), p); };
    return iequals(line, "Filter Settings file") || iequals(line, "No measurement") || starts("Room EQ V") ||
           starts("Dated:") || starts("Notes:") || starts("Equaliser:") || starts("Equalizer:");
}

// UTF-16 to UTF-8. Lone surrogates and a trailing odd byte become U+FFFD.
std::string from_utf16(std::string_view bytes, bool big_endian) {
    std::string out;
    out.reserve(bytes.size() / 2 + 16);
    const auto unit = [&](std::size_t i) {
        const auto a = static_cast<unsigned char>(bytes[i]), b = static_cast<unsigned char>(bytes[i + 1]);
        return static_cast<char32_t>(big_endian ? a << 8 | b : b << 8 | a);
    };
    std::size_t i = 0;
    for (; i + 1 < bytes.size(); i += 2) {
        char32_t cp = unit(i);
        if (cp >= 0xD800 && cp < 0xE000) {
            const char32_t low = cp < 0xDC00 && i + 3 < bytes.size() ? unit(i + 2) : 0;
            if (low >= 0xDC00 && low < 0xE000) {
                cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
                i += 2;
            } else {
                cp = 0xFFFD;
            }
        }
        append_utf8(out, cp);
    }
    if (i < bytes.size()) append_utf8(out, 0xFFFD);
    return out;
}

// A line in an old Windows code page. Equalizer APO reads lines that aren't UTF-8 in the
// system's code page; we take the Western one. 0x80-0x9F (curly quotes and such) differ
// between the two and never appear in a command, so they become U+FFFD.
std::string from_latin1(std::string_view bytes) {
    std::string out;
    out.reserve(bytes.size() + 16);
    for (const char c : bytes) {
        const auto u = static_cast<unsigned char>(c);
        append_utf8(out, u >= 0x80 && u < 0xA0 ? char32_t{0xFFFD} : char32_t{u});
    }
    return out;
}

// What a control character in a line means for the user, or nullptr if there is none.
const char* control_problem(std::string_view line) {
    for (const char c : line) {
        if (c == '\0') return "the line contains a zero byte (is this a UTF-16 file without its marker?)";
        if (c == '\r') return "the line contains a carriage return in the middle";
        if ((static_cast<unsigned char>(c) < 0x20 && c != '\t') || c == 0x7F) return "the line contains a control character";
    }
    return nullptr;
}

// Why a command that Equalizer APO knows and we don't matters to the user.
std::string unsupported_command(std::string_view cmd, std::string_view name, std::string_view params) {
    if (cmd == "include") return "the included file " + quoted(params) + " was not read; import it separately";
    if (cmd == "graphiceq") return "GraphicEQ curves are not supported; AutoEQ also offers a ParametricEQ.txt";
    if (cmd == "convolution") return "Convolution with " + quoted(params) + " is not supported";
    if (cmd == "copy") return "Copy (channel mixing) is not supported";
    if (cmd == "delay") return "Delay is not supported";
    if (cmd == "eval") return "Eval (variables and formulas) is not supported";
    return "the command " + quoted(name) + " is not supported";
}

} // namespace

bool filter_type_from_token(std::string_view token, FilterType& type, std::string& canonical) {
    for (const auto& info : kTypes) {
        if (iequals(info.token, token)) {
            type = info.type;
            canonical = info.token;
            return true;
        }
    }
    return false;
}

bool EqProfile::uses_channels() const noexcept {
    return std::any_of(bands.begin(), bands.end(), [](const EqBand& b) { return b.channel != ChannelTarget::All; });
}

ImportResult import_equalizer_apo(std::string_view text) {
    ImportResult r;
    auto& prof = r.profile;
    Warnings warnings(r.warnings);
    if (text.size() > limits::kMaxFileBytes) {
        r.ok = false;
        warnings.add("the file is larger than " + std::to_string(limits::kMaxFileBytes / (1024 * 1024)) +
                     " MB and was not imported");
        return r;
    }
    std::string converted;
    if (text.substr(0, 3) == "\xEF\xBB\xBF") {
        text.remove_prefix(3);
    } else if (text.substr(0, 2) == "\xFF\xFE" || text.substr(0, 2) == "\xFE\xFF") {
        converted = from_utf16(text.substr(2), text[0] == '\xFE');
        text = converted;
    }

    LineKeeper comments(prof.comments), unsupported(prof.unsupported);
    Tally thousands, not_utf8;
    std::size_t line_no = 0, preamp_line = 0;
    const auto warn = [&](const std::string& why) { warnings.add("line " + std::to_string(line_no) + ": " + why); };
    const auto keep = [&](std::string_view line, const std::string& why) {
        unsupported.add(line);
        warn(why + " (kept as a comment)");
    };

    // What the lines being read apply to.
    std::optional<ChannelTarget> channels = ChannelTarget::All; // nothing: a set we don't support
    std::string device;      // the first Device pattern; a second one is not imported
    bool device_on = true;   // false below a second device's line
    bool playback = true;    // false below "Stage: capture"
    std::size_t if_depth = 0;

    while (!text.empty()) {
        const auto nl = text.find('\n');
        const std::string_view raw = text.substr(0, nl);
        text = nl == std::string_view::npos ? std::string_view{} : text.substr(nl + 1);
        ++line_no;
        if (raw.size() > limits::kMaxLineBytes) {
            warn("the line is longer than " + std::to_string(limits::kMaxLineBytes) + " bytes and was skipped");
            continue;
        }
        std::string_view line = trim(raw);
        if (line.empty()) continue;
        std::string recoded;
        if (!is_valid_utf8(line)) {
            not_utf8.add(line_no);
            recoded = from_latin1(line);
            line = recoded;
        }
        const char* control = control_problem(line);
        if (line.front() == '#' || is_rew_header(line)) {
            comments.add(clean_line(line.front() == '#' ? line.substr(1) : line, limits::kMaxLineBytes));
            if (control) warn(std::string(control) + "; it is a comment, so nothing in it applies");
            continue;
        }
        if (control) { keep(line, control); continue; }

        const auto colon = line.find(':');
        if (colon == std::string_view::npos) { keep(line, "this is not a command"); continue; }
        const std::string_view name = trim(line.substr(0, colon));
        const std::string_view params = trim(line.substr(colon + 1));
        const std::string cmd = lower(name);

        // Device goes before If, If before the rest: Equalizer APO's own order.
        if (cmd == "device") {
            if (matches_every_device(params)) { device_on = true; continue; }
            const std::string wanted = lower(params);
            if (device.empty()) device = wanted;
            device_on = wanted == device;
            keep(line, device_on ? "in Equalizer APO the lines below apply to this device only; here they apply to the whole profile"
                                 : "only the first device's settings are imported; the lines below are not applied");
            continue;
        }
        if (!device_on) { keep(line, "not applied, it is for another device"); continue; }
        if (cmd == "if") { ++if_depth; keep(line, "conditions are not supported; nothing up to EndIf is applied"); continue; }
        if (cmd == "elseif" || cmd == "else" || cmd == "endif") {
            keep(line, if_depth > 0 ? "conditions are not supported" : quoted(name) + " without an If before it");
            if (cmd == "endif" && if_depth > 0) --if_depth;
            continue;
        }
        if (if_depth > 0) { keep(line, "not applied, it is inside an If"); continue; }
        if (cmd != "eval" && params.find('`') != std::string_view::npos) {
            keep(line, "not applied, formulas between ` marks are not supported");
            continue;
        }

        if (cmd == "stage") {
            const std::string stages = lower(params);
            playback = stages.find("mix") != std::string::npos; // pre-mix, post-mix: both are playback
            keep(line, playback ? "stages are not supported; the lines below apply to playback"
                                : "the lines below are for recording devices and are not applied");
            continue;
        }
        if (cmd == "channel") {
            channels = parse_channels(params);
            if (!channels) keep(line, "only the left and right channels are supported, not " + quoted(params) + "; its filters are not applied");
            continue;
        }
        const bool is_preamp = cmd == "preamp", is_filter = cmd.rfind("filter", 0) == 0;
        if (!is_preamp && !is_filter) { keep(line, unsupported_command(cmd, name, params)); continue; }
        if (!playback) { keep(line, "not applied, it is for recording devices"); continue; }

        if (is_preamp) {
            Scanner in(params);
            const auto v = in.number(); // like Equalizer APO, "dB" may be missing
            if (!v) { keep(line, "the preamp " + quoted(params) + " is not a number"); continue; }
            if (channels != ChannelTarget::All) { keep(line, "a preamp for one channel is not supported"); continue; }
            in.accept("dB");
            if (!in.at_end()) warn(quoted(in.peek()) + " after the preamp was not understood and was ignored");
            // Equalizer APO adds up several preamps. The bound only keeps the sum finite.
            clamp_to(prof.preamp_db += *v, -1e307, 1e307);
            preamp_line = line_no;
            continue;
        }

        if (!channels) { keep(line, "not applied, it is for a channel that is not supported"); continue; }
        FilterLine f = parse_filter(params);
        if (f.empty_slot) continue;
        if (!f.problem.empty()) { keep(line, f.problem); continue; }
        if (prof.bands.size() >= EqProfile::kMaxBands) {
            keep(line, "there are more than " + std::to_string(EqProfile::kMaxBands) + " filters");
            continue;
        }
        if (f.thousands) thousands.add(line_no, short_number(f.band.freq_hz));
        for (const auto& note : f.notes) warn(note);
        f.band.channel = *channels;
        prof.bands.push_back(std::move(f.band));
    }

    if (const double sum = prof.preamp_db; clamp_to(prof.preamp_db, limits::kPreampMinDb, limits::kPreampMaxDb)) {
        line_no = preamp_line;
        warn(clamp_note("preamp", sum, limits::kPreampMinDb, limits::kPreampMaxDb, prof.preamp_db, " dB"));
    }
    if (thousands.count > 0) {
        line_no = thousands.first_line;
        warn("the frequency was read as " + thousands.example +
             " Hz: three digits after the point or comma are thousands, as in Equalizer APO" + thousands.more());
    }
    if (not_utf8.count > 0) {
        line_no = not_utf8.first_line;
        warn("the text is not UTF-8 and was read as Western Windows text" + not_utf8.more());
    }
    if (const auto lost = comments.dropped() + unsupported.dropped(); lost > 0)
        warnings.add(std::to_string(lost) + " comments and unsupported lines were too many to keep and were left out");
    warnings.finish();
    return r;
}

std::string export_equalizer_apo(const EqProfile& prof) {
    std::string out;
    // Each entry is written as whole comment lines, whatever it contains.
    const auto write_comments = [&out](const std::vector<std::string>& entries, const std::string& prefix) {
        std::vector<std::string> lines;
        LineKeeper keeper(lines);
        for (const auto& e : entries) keeper.add(e);
        for (const auto& l : lines) out += l.empty() ? "#\n" : prefix + l + "\n";
    };
    write_comments(prof.comments, "# ");
    write_comments(prof.unsupported, "# [unsupported] ");
    if (std::isfinite(prof.preamp_db)) out += "Preamp: " + number_text(prof.preamp_db) + " dB\n";
    else out += "# [left out] Preamp: not a number\n";

    ChannelTarget current = ChannelTarget::All;
    int n = 0;
    // All-channel bands first, then left, then right, so each Channel line appears once.
    for (const auto group : {ChannelTarget::All, ChannelTarget::Left, ChannelTarget::Right}) {
        for (const auto& b : prof.bands) {
            if (b.channel != group) continue;
            if (b.channel != current) {
                out += std::string("Channel: ") + channel_name(b.channel) + "\n";
                current = b.channel;
            }
            const std::string start = "Filter " + std::to_string(++n) + ": ";
            // A band that import would refuse (only possible if the program made it) is not
            // written as a filter.
            EqBand checked = b;
            std::string problem;
            std::vector<std::string> notes;
            if (!check_band(checked, problem, notes)) {
                out += "# [left out] " + start + problem + "\n";
                continue;
            }
            // The type name says whether a shelf with a width is given by corner or by
            // centre frequency, so it has to follow corner_freq.
            std::string token = canonical_token(b);
            double slope = b.width_kind == WidthKind::ShelfSlopeDb ? b.width : 0.0;
            if (is_shelf(b.type)) {
                const bool low = b.type == FilterType::LowShelf;
                if (b.corner_freq) token = low ? "LS" : "HS";
                else if (b.width_kind != WidthKind::Default) token = low ? "LSC" : "HSC";
                if (b.corner_freq && b.width_kind == WidthKind::Default) slope = kDefaultShelfSlopeDb;
            }
            // Equalizer APO reads "100.125 Hz" as 100125 Hz (see Scanner::frequency); a
            // fourth decimal avoids that.
            std::string freq = number_text(b.freq_hz);
            if (freq.size() >= 5 && freq[freq.size() - 4] == '.') freq += '0';

            out += start + (b.enabled ? "ON " : "OFF ") + token;
            if (slope > 0) out += " " + number_text(slope) + " dB";
            out += " Fc " + freq + " Hz";
            if (has_gain(b.type)) out += " Gain " + number_text(b.gain_db) + " dB";
            if (b.width_kind == WidthKind::Q) out += " Q " + number_text(b.width);
            if (b.width_kind == WidthKind::BandwidthOct) out += " BW Oct " + number_text(b.width);
            out += "\n";
        }
    }
    if (current != ChannelTarget::All) out += "Channel: all\n";
    return out;
}

double shelf_max_slope_db(double gain_db) noexcept {
    // The slope S of a shelf with quality Q: S = 1 / ((1/Q^2 - 2) / (A + 1/A) + 1).
    const double A = std::pow(10.0, gain_db / 40.0);
    return 12.0 / ((1.0 / (limits::kShelfQMax * limits::kShelfQMax) - 2.0) / (A + 1.0 / A) + 1.0);
}

dsp::FilterSpec to_filter_spec(const EqBand& b, double fs) noexcept {
    constexpr double kPi = std::numbers::pi;
    dsp::FilterSpec s;
    s.type = b.type;
    s.freq_hz = b.freq_hz;
    s.gain_db = has_gain(b.type) ? b.gain_db : 0.0;
    s.slope_db = 12; // Equalizer APO pass filters are always 2nd order

    if (is_shelf(b.type)) {
        // Engine shelves take slope S. Convert Q (gain dependent) or dB/oct to S.
        const double A = std::pow(10.0, b.gain_db / 40.0);
        double S = kDefaultShelfSlopeDb / 12.0;
        if (b.width_kind == WidthKind::ShelfSlopeDb) S = b.width / 12.0;
        if (b.width_kind == WidthKind::Q) S = 1.0 / ((1.0 / (b.width * b.width) - 2.0) / (A + 1.0 / A) + 1.0);
        s.q = S;
        if (b.corner_freq) {
            const double factor = std::pow(10.0, std::abs(b.gain_db) / 80.0 / S);
            s.freq_hz = b.type == FilterType::LowShelf ? b.freq_hz * factor : b.freq_hz / factor;
        }
        return s;
    }

    switch (b.width_kind) {
    case WidthKind::Q: s.q = b.width; break;
    case WidthKind::BandwidthOct: {
        // Digital bandwidth definition (RBJ cookbook, as Equalizer APO uses it).
        const double f = std::clamp(b.freq_hz, 1.0, 0.49 * fs);
        const double w0 = 2.0 * kPi * f / fs;
        s.q = 1.0 / (2.0 * std::sinh(std::numbers::ln2 / 2.0 * b.width * w0 / std::sin(w0)));
        break;
    }
    case WidthKind::ShelfSlopeDb:
    case WidthKind::Default:
        s.q = b.type == FilterType::Notch ? 30.0 : std::numbers::sqrt2 / 2.0;
        break;
    }
    return s;
}

} // namespace res::config
