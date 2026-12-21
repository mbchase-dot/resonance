// FIX-UI, FIX-UI-2: feeds mutated profile files to both importers, and valid TOML written in
// every way to the TOML reader. Deterministic: the same files on every run. For a long run build
// with sanitizers and more iterations, e.g.
//   cmake -B build/asan -DCMAKE_CXX_FLAGS="-fsanitize=address,undefined,float-cast-overflow
//     -fno-sanitize-recover=all -DRES_FUZZ_ITERATIONS=1000000"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <iterator>
#include <limits>
#include <memory>
#include <ostream>
#include <random>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <doctest/doctest.h>

#include "../src/res_config/src/toml_reader.hpp" // not public: a profile uses only part of TOML
#include "eq_fixtures.hpp"
#include "res/config/limits.hpp"
#include "res/config/profile.hpp"

#ifndef RES_FUZZ_ITERATIONS
#define RES_FUZZ_ITERATIONS 2000 // of each test; some seconds in a debug build
#endif

using namespace res::config;

namespace {

const char* const kToml =
    "schema = 1\n"
    "name = \"HD 650 (AutoEQ)\"\n"
    "\n"
    "[device]                       # optional\n"
    "endpoint_id = \"{0.0.0.00000000}.{a1b2}\"\n"
    "friendly_name = 'Headphones (MOONRIVER 3)'\n"
    "\n"
    "[eq]\n"
    "preamp_db = -6.1\n"
    "comments = [\"Imported from AutoEQ\", \"\"\"two\nlines\"\"\"]\n"
    "unsupported = ['GraphicEQ: 20 0; 40 1.5']\n"
    "\n"
    "[[eq.band]]\n"
    "type = \"LSC\"\nfreq_hz = 105.0\ngain_db = 6.4\nq = 0.7\nenabled = true\nchannel = \"all\"\ncorner = false\n"
    "[[eq.band]]\n"
    "type = \"PEQ\"\nfreq_hz = 2_100\ngain_db = -3\nbw_oct = 0.333\nchannel = \"L\"\n"
    "[[eq.band]]\n"
    "type = \"HS\"\nfreq_hz = 8e3\ngain_db = 2.5\nslope_db = 6\n"
    "[[eq.band]]\n"
    "type = \"NO\"\nfreq_hz = 0x32\nenabled = false\n"
    "\n"
    "[limiter]\n"
    "enabled = true\nceiling_db = -1.0\nrelease_ms = 100.0\n";

class Mutator {
public:
    // `words` go anywhere, `values` replace whole words of the file.
    Mutator(std::vector<std::string> seeds, std::vector<std::string> words, std::vector<std::string> values, unsigned seed)
        : seeds_(std::move(seeds)), words_(std::move(words)), values_(std::move(values)), rng_(seed) {}

    std::string next() {
        std::string s = seeds_[pick(seeds_.size())];
        // Half the files get few, small changes, so that they still parse a long way.
        const bool gentle = pick(2) == 0;
        for (std::size_t n = 1 + pick(gentle ? 2 : 6); n > 0; --n) {
            if (gentle && pick(3) == 0) mutate_token(s);
            else if (gentle) replace_value(s);
            else mutate(s);
        }
        return s;
    }

private:
    std::size_t pick(std::size_t n) { return n == 0 ? 0 : static_cast<std::size_t>(rng_()) % n; }
    char byte() { return static_cast<char>(static_cast<unsigned char>(pick(256))); }

    // Swaps one space-separated word for another.
    void replace_value(std::string& s) {
        const std::size_t from = s.find_first_not_of(" \r\n", pick(s.size() + 1));
        if (from == std::string::npos) return;
        const std::size_t begin = s.find_last_of(" \n", from) + 1; // npos + 1 is 0
        s.replace(begin, std::min(s.find_first_of(" \r\n", from), s.size()) - begin, values_[pick(values_.size())]);
    }

    // A number of characters that brings `size` close to that of a likely buffer: toml++ looks
    // back 128 characters, and one off-by-one there needed a token of 125 or 126.
    std::size_t filling(std::size_t size) {
        const std::size_t buffers[] = {32, 64, 128, 128, 128, 256, 1024, 65'536};
        const std::size_t target = buffers[pick(pick(20) == 0 ? 8 : 7)] + pick(5) - 3;
        return target > size ? target - size : 1 + pick(4);
    }

    // Changes one token as a whole: longer than a buffer, nested, or with characters that only
    // belong in quotes.
    void mutate_token(std::string& s) {
        std::size_t from = pick(s.size() + 1);
        if (const auto value = s.find("= ", from); value != std::string::npos && pick(4) > 0) from = value + 1; // TOML: mostly values
        from = s.find_first_not_of(" \t\r\n", from);
        if (from == std::string::npos) return;
        const std::size_t begin = s.find_last_of(" \t\r\n", from) + 1; // npos + 1 is 0
        const std::size_t len = std::min(s.find_first_of(" \t\r\n", from), s.size()) - begin;
        std::string token = s.substr(begin, len);
        const std::size_t at = pick(token.size());
        switch (pick(9)) {
        case 0: token.insert(at, filling(token.size()), token[at]); break;
        case 1: token.insert(at, filling(token.size()), "_.-:0e"[pick(6)]); break;
        case 2:
        case 3: { // a date, whole or with a part that is far too long
            const char* const dates[] = {"1979-05-27", "2020-01-0", "07:32:00", "1979-05-27T07:32:00Z", "1979-05-27T07:32:00.5-07:00"};
            token = dates[pick(5)];
            if (pick(3) > 0) token.insert(1 + pick(token.size()), filling(token.size()), "_0-:"[pick(4) * pick(2)]);
            token += pick(2) == 0 ? " 07:32:00" : " 0";
            break;
        }
        case 4: { // one of each kind that parsers look up in tables
            const char* const strange[] = {"\xC3\xA9", "\xCE\xA9", "\xE3\x81\x82", "\xE4\xB8\xAD", "\xEF\xAC\x81", "\xF0\x9F\x8E\xA7", "\xC2\xA0", "\xC2\x85",
                                           "\xE2\x80\x8B", "\xE2\x80\xA8", "\xE3\x80\x80", "\xE1\x9A\x80", "\xEF\xBB\xBF", "\xED\xA0\x80", "\xC3", "\xFF"};
            token.insert(at, strange[pick(16)]);
            break;
        }
        case 5: { // up to and over the limits on nesting, now and then far over
            const std::pair<const char*, const char*> around[] = {{"[", "]"}, {"{a=", "}"}, {"[{a=", "}]"}, {"a.", ""}, {"\"a\".", ""}, {"[[", "]]"}, {"[", ""}};
            const auto& [open, close] = around[pick(7)];
            std::string before, after;
            for (std::size_t n = pick(20) == 0 ? 20'000 : 1 + pick(20); n > 0; --n) {
                before += open;
                after += close;
            }
            token = before + token + after;
            break;
        }
        case 6: for (char& c : token) if (((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')) && pick(2) == 0) c = static_cast<char>(c ^ 0x20); break;
        case 7: { // the token again and again, as in "Q1Q1Q1"
            const std::string once = token;
            for (std::size_t n = filling(0) / once.size() + 1; n > 0; --n) token += once;
            break;
        }
        case 8: token = values_[pick(values_.size())] + words_[pick(words_.size())]; break;
        }
        s.replace(begin, len, token);
    }

    void mutate(std::string& s) {
        if (pick(3) == 0) return mutate_token(s);
        const std::size_t at = pick(s.size() + 1);
        const std::size_t len = std::min(pick(pick(4) == 0 ? 400 : 12), s.size() - at);
        switch (pick(9)) {
        case 0: if (at < s.size()) s[at] = byte(); break;
        case 1: if (at < s.size()) s[at] = static_cast<char>(s[at] ^ (1 << pick(8))); break;
        case 2: s.insert(at, 1, byte()); break;
        case 3: s.erase(at, len); break;
        case 4: s.insert(at, s.substr(pick(s.size() + 1), pick(200))); break;    // copy from elsewhere
        case 5: s.replace(at, len, words_[pick(words_.size())]); break;
        case 6: s.insert(at, words_[pick(words_.size())]); break;
        case 7: s.insert(at, 1 + pick(pick(20) == 0 ? 70'000 : 300), words_[pick(words_.size())].front()); break;
        case 8: { // a piece of another file
            const std::string& other = seeds_[pick(seeds_.size())];
            s.insert(at, other.substr(pick(other.size() + 1), pick(300)));
            break;
        }
        }
    }

    std::vector<std::string> seeds_, words_, values_;
    std::mt19937 rng_;
};

// One line of valid UTF-8 without control characters.
bool is_clean_line(const std::string& s) {
    std::size_t i = 0;
    while (i < s.size()) {
        const auto c = static_cast<unsigned char>(s[i]);
        if ((c < 0x20 && c != '\t') || c == 0x7F) return false;
        const std::size_t n = c < 0x80 ? 1 : c >= 0xC2 && c < 0xE0 ? 2 : c >= 0xE0 && c < 0xF0 ? 3 : c >= 0xF0 && c < 0xF5 ? 4 : 0;
        if (n == 0 || i + n > s.size()) return false;
        for (std::size_t k = 1; k < n; ++k)
            if ((static_cast<unsigned char>(s[i + k]) & 0xC0) != 0x80) return false;
        i += n;
    }
    return true;
}

bool all_clean(const std::vector<std::string>& v) { return std::all_of(v.begin(), v.end(), is_clean_line); }

// The filters the engine gets, in the order the Equalizer APO export writes them.
std::vector<EqBand> by_channel(const EqProfile& p) {
    std::vector<EqBand> out;
    for (const auto ch : {ChannelTarget::All, ChannelTarget::Left, ChannelTarget::Right})
        std::copy_if(p.bands.begin(), p.bands.end(), std::back_inserter(out), [ch](const EqBand& b) { return b.channel == ch; });
    return out;
}
bool same_sound(const EqProfile& a, const EqProfile& b) {
    if (a.preamp_db != b.preamp_db || a.bands.size() != b.bands.size()) return false;
    const auto x = by_channel(a), y = by_channel(b);
    for (std::size_t i = 0; i < x.size(); ++i) {
        const auto s = to_filter_spec(x[i], 48000.0), t = to_filter_spec(y[i], 48000.0);
        if (x[i].enabled != y[i].enabled || x[i].channel != y[i].channel || s.type != t.type || s.freq_hz != t.freq_hz ||
            s.gain_db != t.gain_db || s.q != t.q)
            return false;
    }
    return true;
}

// What must hold for anything an importer returns. Empty if it does.
std::string broken_promise(const EqProfile& p, const std::vector<std::string>& warnings) {
    using namespace limits;
    const auto in = [](double v, double lo, double hi) { return v >= lo && v <= hi; }; // false for NaN
    if (!in(p.preamp_db, kPreampMinDb, kPreampMaxDb)) return "preamp out of range";
    if (p.bands.size() > EqProfile::kMaxBands) return "too many bands";
    for (const auto& b : p.bands) {
        if (!in(b.freq_hz, kFreqMinHz, kFreqMaxHz)) return "frequency out of range";
        // Nothing is left for the engine to move into its own range without a word (U6).
        if (!in(to_filter_spec(b, 192000.0).freq_hz, kFreqMinHz, kFreqMaxHz)) return "centre frequency out of range";
        if (!in(b.gain_db, -kGainMaxDb, kGainMaxDb)) return "gain out of range";
        if (!in(b.width, 0.0, 12.0 * 50)) return "width out of range";
        for (const double fs : {44100.0, 48000.0, 192000.0}) {
            const auto s = res::dsp::design(to_filter_spec(b, fs), fs);
            const auto& c = s.sections[0];
            if (!(std::abs(c.a2) < 1.0 && std::abs(c.a1) < 1.0 + c.a2)) return "unstable filter";
            if (!std::isfinite(c.b0 + c.b1 + c.b2)) return "filter is not finite";
        }
    }
    if (p.comments.size() > kMaxKeptLines || p.unsupported.size() > kMaxKeptLines) return "too many lines kept";
    if (!all_clean(p.comments) || !all_clean(p.unsupported)) return "kept text is not clean";
    if (warnings.size() > kMaxWarnings + 1) return "too many warnings";
    if (!all_clean(warnings)) return "warning is not one clean line";
    for (const auto& w : warnings) if (w.size() > 500) return "warning too long";

    const auto apo = import_equalizer_apo(export_equalizer_apo(p));
    if (!same_sound(p, apo.profile)) return "Equalizer APO round trip changed the sound";
    return {};
}

std::string broken_promise(const Profile& p, const std::vector<std::string>& warnings) {
    using namespace limits;
    if (auto why = broken_promise(p.eq, warnings); !why.empty()) return why;
    if (!(p.limiter.ceiling_db >= kCeilingMinDb && p.limiter.ceiling_db <= kCeilingMaxDb)) return "ceiling out of range";
    if (!(p.limiter.release_ms >= kReleaseMinMs && p.limiter.release_ms <= kReleaseMaxMs)) return "release out of range";
    if (!is_clean_line(p.name) || !is_clean_line(p.device.endpoint_id) || !is_clean_line(p.device.friendly_name))
        return "name is not clean";
    const std::string text = profile_to_toml(p);
    const auto again = profile_from_toml(text);
    if (!again.ok) return "our own TOML can't be read: " + again.errors.at(0);
    if (!again.warnings.empty()) return "our own TOML gives a warning: " + again.warnings[0];
    if (!same_sound(p.eq, again.profile.eq)) return "TOML round trip changed the sound";
    if (profile_to_toml(again.profile) != text) return "TOML round trip changed the text";
    return {};
}

using res::config::detail::read_toml;
using res::config::detail::TomlTable;
using res::config::detail::TomlValue;

// Makes up a table and writes it as TOML, each part in a random one of the ways TOML has. So
// the right answer comes from here and not from another reading of the text.
class TomlWriter {
public:
    using Kind = TomlValue::Kind;

    explicit TomlWriter(unsigned seed) : rng_(seed) {}

    std::pair<std::unique_ptr<TomlTable>, std::string> next() {
        auto t = table(0);
        out_ = pick(9) == 0 ? "\xEF\xBB\xBF" : "";
        body(*t, {});
        if (pick(4) == 0) out_ += "# the end, without a line break";
        return {std::move(t), out_};
    }

private:
    std::size_t pick(std::size_t n) { return static_cast<std::size_t>(rng_()) % n; }

    // --- what to write ---

    std::string text() {
        const char* const pieces[] = {"a", "B7", " ", "\t", "\n", "\r", "\r\n", "\"", "\"\"\"", "'", "''", "\\", "\\n", "#", "=", "[x]", "\xC3\xA9", "\xCE\xA9",
                                      "\xE3\x81\x82", "\xC2\xA0", "\xE2\x80\xA8", "\xF0\x9F\x8E\xA7", "\x01", "\x7F", "1979-05-27", ","};
        std::string s;
        for (std::size_t n = pick(6); n > 0; --n) s += pick(40) == 0 ? std::string(1, '\0') : pieces[pick(std::size(pieces))];
        return s;
    }
    TomlValue value(int depth) {
        TomlValue v(static_cast<Kind>(pick(depth < 4 ? 7 : 5)));
        switch (v.kind) {
        case Kind::Boolean: v.boolean = pick(2) == 0; break;
        case Kind::Integer:
            v.integer = static_cast<std::int64_t>(static_cast<std::uint64_t>(rng_()) << 32 | rng_()) >> pick(64);
            if (pick(20) == 0) v.integer = pick(2) == 0 ? std::numeric_limits<std::int64_t>::lowest() : (std::numeric_limits<std::int64_t>::max)();
            break;
        case Kind::Float:
            v.number = std::ldexp(static_cast<double>(rng_()) - 2147483648.0, pick(4) == 0 ? static_cast<int>(pick(1900)) - 950 : static_cast<int>(pick(60)) - 40);
            if (pick(12) == 0) v.number = pick(3) == 0 ? std::nan("") : pick(2) == 0 ? HUGE_VAL : -HUGE_VAL;
            break;
        case Kind::String: v.text = text(); break;
        case Kind::DateTime: break;
        case Kind::Array: {
            const bool of_tables = pick(2) == 0;
            for (std::size_t n = pick(4); n > 0; --n) {
                if (of_tables) {
                    v.items.emplace_back(Kind::Table);
                    v.items.back().table = table(depth + 1);
                } else {
                    v.items.push_back(value(depth + 1));
                }
            }
            break;
        }
        case Kind::Table: v.table = table(depth + 1); break;
        }
        return v;
    }
    std::unique_ptr<TomlTable> table(int depth) {
        auto t = std::make_unique<TomlTable>(TomlTable::Origin::Header);
        const char* const names[] = {"a", "b", "c", "eq", "band", "1", "-_", "2020-01-01", "true", "a b", "a.b", "", "\xC3\xA9", "\"", "'\\'"};
        for (std::size_t n = pick(5); n > 0; --n) {
            const std::string key = pick(10) == 0 ? text() : names[pick(std::size(names))];
            if (!t->get(key)) t->fields.emplace(key, value(depth));
        }
        return t;
    }

    // --- how to write it ---

    std::string space() { return pick(3) == 0 ? "" : pick(6) == 0 ? "\t " : " "; }
    std::string line_end() {
        std::string s = space();
        if (pick(8) == 0) s += "# \xC3\xA9 = [\"";
        s += pick(6) == 0 ? "\r\n" : "\n";
        return pick(8) == 0 ? s + line_end() : s;
    }
    // The inside of a text in double quotes, or in three of them if it may have lines.
    std::string escaped(const std::string& s, bool lines) {
        std::string o;
        int quotes = 0; // in a row, written as they are
        for (std::size_t i = 0; i < s.size(); ++i) {
            const char c = s[i];
            const unsigned code = static_cast<unsigned char>(c);
            char hex[16];
            std::snprintf(hex, sizeof hex, pick(2) == 0 ? "\\u%04X" : "\\U%08x", code);
            const bool plain_quote = c == '"' && lines && quotes < 2 && pick(2) == 0;
            quotes = plain_quote ? quotes + 1 : 0;
            if (plain_quote) o += c;
            else if (c == '"' || c == '\\') o += std::string("\\") + c;
            else if (c == '\n' && lines && pick(4) > 0) o += pick(4) == 0 ? "\r\n" : "\n";
            else if (c == '\n' && pick(2) == 0) o += "\\n";
            else if (c == '\t' && pick(2) == 0) o += "\\t";
            else if ((code < 0x20 && c != '\t') || code == 0x7F || (code < 0x80 && pick(20) == 0)) o += hex;
            else o += c;
            // A \ at the end of a line hides the break and the space after it.
            const unsigned next = i + 1 < s.size() ? static_cast<unsigned char>(s[i + 1]) : 'x';
            if (lines && next > 0x20 && (next & 0xC0u) != 0x80 && pick(8) == 0) { // not inside a character
                o += "\\ \t\n\n  \r\n  ";
                quotes = 0;
            }
        }
        return o;
    }
    std::string quoted_text(const std::string& s, bool may_have_lines) {
        const auto literal = [&](bool lines) { // can it be in single quotes?
            return std::none_of(s.begin(), s.end(), [&](char c) {
                return (static_cast<unsigned char>(c) < 0x20 && c != '\t' && !(c == '\n' && lines)) || c == 0x7F || (c == '\'' && !lines);
            }) && s.find("'''") == std::string::npos;
        };
        const std::string first = s.substr(0, 1) == "\n" || pick(2) == 0 ? "\n" : ""; // doesn't count
        switch (pick(4)) {
        case 0: if (literal(false)) return "'" + s + "'"; break;
        case 1: if (may_have_lines && literal(true)) return "'''" + first + s + "'''"; break;
        case 2: if (may_have_lines) return "\"\"\"" + first + escaped(s, true) + "\"\"\""; break;
        default: break;
        }
        return "\"" + escaped(s, false) + "\"";
    }
    std::string name(const std::string& s) {
        const bool bare = !s.empty() && s.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_") == std::string::npos;
        return bare && pick(4) > 0 ? s : quoted_text(s, false);
    }
    // Puts a "_" between some of the decimal digits.
    std::string spaced(std::string s) {
        const auto digit = [&](std::size_t i) { return s[i] >= '0' && s[i] <= '9'; };
        for (std::size_t i = s.size(); i > 1; --i)
            if (i < s.size() && digit(i) && digit(i - 1) && pick(6) == 0) s.insert(i, 1, '_');
        return s;
    }
    std::string integer(std::int64_t v) {
        if (v < 0 || pick(4) > 0) return spaced((v >= 0 && pick(5) == 0 ? "+" : "") + std::to_string(v));
        const std::pair<const char*, unsigned> bases[] = {{"0x", 16}, {"0o", 8}, {"0b", 2}};
        const auto& [prefix, base] = bases[pick(3)];
        std::string digits;
        for (auto rest = static_cast<std::uint64_t>(v); rest > 0 || digits.empty(); rest /= base)
            digits.insert(digits.begin(), "0123456789abcdef0123456789ABCDEF"[rest % base + 16 * pick(2)]);
        return prefix + spaced(std::string(pick(3), '0') + digits);
    }
    std::string number(double v) {
        if (std::isnan(v)) return pick(2) == 0 ? "nan" : "-nan";
        if (std::isinf(v)) return v < 0 ? "-inf" : pick(2) == 0 ? "inf" : "+inf";
        char buf[64];
        std::snprintf(buf, sizeof buf, pick(2) == 0 ? "%.17g" : "%.16e", v);
        std::string s = buf;
        if (s.find_first_of(".e") == std::string::npos) s += pick(2) == 0 ? ".0" : "e0";
        if (pick(4) == 0) std::replace(s.begin(), s.end(), 'e', 'E');
        return spaced(s);
    }
    std::string inline_value(const TomlValue& v) {
        switch (v.kind) {
        case Kind::Boolean: return v.boolean ? "true" : "false";
        case Kind::Integer: return integer(v.integer);
        case Kind::Float: return number(v.number);
        case Kind::String: return quoted_text(v.text, true);
        case Kind::DateTime: {
            const char* const some[] = {"1979-05-27", "2000-02-29", "07:32:00", "23:59:59.123456789123", "1979-05-27T07:32:00Z", "1979-05-27 07:32:00", "1979-05-27t00:32:00.5-07:00"};
            return some[pick(std::size(some))];
        }
        case Kind::Array: {
            std::string s = "[";
            for (std::size_t i = 0; i < v.items.size(); ++i) {
                if (pick(5) == 0) s += line_end();
                s += space() + inline_value(v.items[i]);
                if (pick(9) == 0) s += line_end();
                if (i + 1 < v.items.size() || pick(4) == 0) s += ",";
            }
            return s + (pick(5) == 0 ? line_end() : space()) + "]";
        }
        case Kind::Table: break;
        }
        std::string s = "{", comma;
        for (const auto& [key, field] : v.table->fields) {
            s += comma + space() + name(key) + space() + "=" + space() + inline_value(field) + space();
            comma = ",";
        }
        return s + space() + "}";
    }
    // "start.a.b = 1", one line for each value in a table.
    void dotted(const std::string& start, const TomlTable& t) {
        for (const auto& [key, field] : t.fields) {
            const std::string path = start + name(key) + space();
            if (field.kind == Kind::Table && !field.table->fields.empty() && pick(2) == 0) dotted(path + "." + space(), *field.table);
            else out_ += space() + path + "=" + space() + inline_value(field) + line_end();
        }
    }
    // The lines of a table, and then the tables in it that get a header of their own.
    void body(const TomlTable& t, const std::vector<std::string>& path) {
        std::vector<std::pair<std::string, const TomlValue*>> with_header;
        for (const auto& [key, field] : t.fields) {
            const bool tables = field.kind == Kind::Array && !field.items.empty() &&
                                std::all_of(field.items.begin(), field.items.end(), [](const TomlValue& i) { return i.kind == Kind::Table; });
            if ((tables || field.kind == Kind::Table) && pick(3) > 0) with_header.emplace_back(key, &field);
            else if (field.kind == Kind::Table && !field.table->fields.empty() && pick(2) == 0) dotted(name(key) + ".", *field.table);
            else out_ += space() + name(key) + space() + "=" + space() + inline_value(field) + line_end();
        }
        std::shuffle(with_header.begin(), with_header.end(), rng_);
        for (const auto& [key, field] : with_header) {
            std::vector<std::string> sub = path;
            sub.push_back(key);
            const auto header = [&](const char* open, const char* close) {
                std::string line;
                for (const auto& part : sub) line += (line.empty() ? "" : ".") + space() + name(part) + space();
                out_ += space() + open + line + close + line_end();
            };
            if (field->kind == Kind::Table) {
                header("[", "]");
                body(*field->table, sub);
            }
            for (const auto& item : field->items) {
                header("[[", "]]");
                body(*item.table, sub);
            }
        }
    }

    std::mt19937 rng_;
    std::string out_;
};

bool same_toml(const TomlValue& a, const TomlValue& b);
bool same_toml(const TomlTable& a, const TomlTable& b) {
    return a.fields.size() == b.fields.size() &&
           std::equal(a.fields.begin(), a.fields.end(), b.fields.begin(),
                      [](const auto& x, const auto& y) { return x.first == y.first && same_toml(x.second, y.second); });
}
bool same_toml(const TomlValue& a, const TomlValue& b) {
    if (a.kind != b.kind) return false;
    switch (a.kind) {
    case TomlValue::Kind::Boolean: return a.boolean == b.boolean;
    case TomlValue::Kind::Integer: return a.integer == b.integer;
    case TomlValue::Kind::Float: return a.number == b.number || (std::isnan(a.number) && std::isnan(b.number));
    case TomlValue::Kind::String: return a.text == b.text;
    case TomlValue::Kind::DateTime: return true;
    case TomlValue::Kind::Table: return same_toml(*a.table, *b.table);
    case TomlValue::Kind::Array: break;
    }
    return std::equal(a.items.begin(), a.items.end(), b.items.begin(), b.items.end(),
                      [](const TomlValue& x, const TomlValue& y) { return same_toml(x, y); });
}

} // namespace

TEST_CASE("fuzz: valid TOML reads as what was written, whichever way it was written") {
    TomlWriter writer(42);
    std::size_t bytes = 0;
    for (long i = 0; i < RES_FUZZ_ITERATIONS; ++i) {
        const auto file = writer.next();
        std::string error;
        const auto got = read_toml(file.second, error);
        if (!got) FAIL("iteration ", i, ": refused, ", error, "\n", file.second);
        if (!same_toml(*file.first, *got)) FAIL("iteration ", i, ": other values\n", file.second);
        bytes += file.second.size();
    }
    MESSAGE(RES_FUZZ_ITERATIONS, " files, ", bytes / RES_FUZZ_ITERATIONS, " bytes on average");
}

TEST_CASE("fuzz: mutated Equalizer APO files keep every promise") {
    Mutator files({res::test::kAutoEqParametric, res::test::autoeq_graphic(), res::test::kRewExport, res::test::kApoConfig,
                   res::test::as_utf16(res::test::kAutoEqParametric, false), res::test::as_utf16(res::test::kRewExport, true)},
                  {"nan", "inf", "-inf", "1e400", "1e-400", "1e300", "-1e300", "0", "-0", "1,5", "1.234.567", "0x10", "+-5", ".", "e", " ",
                   "\t", "\n", "\r", "\r\n", std::string(1, '\0'), "\xEF\xBB\xBF", "\xFF\xFE", "\xC2\xA0", "\xE2\x80\xA8", "#", ":", ";",
                   "`x`", "Fc ", "Hz", "Gain ", "dB", "Q ", "BW Oct ", "ON ", "OFF ", "None", "LSC 12 dB", "HS 6dB", "PK", "AP", "\nFilter: ",
                   "\nPreamp: ", "\nChannel: ", "\nDevice: ", "\nIf: ", "\nEndIf:", "\nStage: ", "\nInclude: ", "\nEval: ", "\nCopy: "},
                  {"nan", "inf", "1e400", "1e300", "-1e300", "0", "-1", "0.5", "1.234", "12,5", "30", "1000", "96000", "1e5", "PK", "LS", "LSC",
                   "HS", "NO", "LP", "12dB", "Q", "Gain", "Fc", "BW", "Oct", "dB", "Hz", "OFF", "L", "R", "all", "If:", "EndIf:", "Channel:", "Preamp:"},
                  20261221);
    std::size_t bands = 0, warnings = 0;
    for (long i = 0; i < RES_FUZZ_ITERATIONS; ++i) {
        const std::string text = files.next();
        const auto r = import_equalizer_apo(text);
        std::string why = r.ok ? broken_promise(r.profile, r.warnings) : "refused a small file";
        if (why.empty()) { // and on through the profile file
            Profile p;
            p.eq = r.profile;
            why = broken_promise(p, r.warnings);
        }
        if (!why.empty()) FAIL("iteration ", i, ": ", why, "\n", text);
        bands += r.profile.bands.size();
        warnings += r.warnings.size();
    }
    // Most files still have most of their filters, so the test reaches past the first check.
    MESSAGE(RES_FUZZ_ITERATIONS, " files, ", bands, " bands, ", warnings, " warnings");
    CHECK(bands > 3u * RES_FUZZ_ITERATIONS);
    CHECK(warnings > 1u * RES_FUZZ_ITERATIONS);
}

TEST_CASE("fuzz: mutated TOML profiles keep every promise") {
    std::vector<std::string> seeds = {kToml};
    for (const char* apo : {res::test::kAutoEqParametric, res::test::kApoConfig}) {
        Profile p;
        p.eq = import_equalizer_apo(apo).profile;
        seeds.push_back(profile_to_toml(p));
    }
    Mutator files(std::move(seeds),
                  {"nan", "inf", "-inf", "1e400", "1e300", "-1e300", "0", "9223372036854775807", "0x1F", "0b1", "1_0", "true", "\"", "'", "\"\"\"",
                   "'''", "\\", "\\n", "\\u0000", "\\uD800", "\\U0010FFFF", "[", "]", "[[", "]]", "{", "}", "{a=1}", "=", ",", ".", "a.b.c", "#", "\n",
                   "\r", "\r\n", std::string(1, '\0'), "\xEF\xBB\xBF", "\xFF", "\xE2\x80\xA8", "1979-05-27T07:32:00Z", "07:32:00", "eq", "eq.band",
                   "[eq]\n", "[[eq.band]]\n", "[limiter]\n", "q = 1\n", "bw_oct = 1\n", "slope_db = 12\n", "corner = true\n", "channel = \"R\"\n",
                   "type = \"LSC\"\n", "type = \"HS\"\n", "schema = 1\n"},
                  {"nan", "inf", "-inf", "1e300", "-1e300", "0", "-1", "0.5", "2.5", "30", "1000", "96000", "1e5", "9223372036854775807", "true",
                   "false", "\"LSC\"", "\"LS\"", "\"HS\"", "\"pk\"", "\"NO\"", "\"L\"", "\"R\"", "\"a\\nPreamp: 20 dB\"", "''", "[1]", "[]", "{a = 1}",
                   "07:32:00"},
                  1221);
    std::size_t loaded = 0, bands = 0;
    for (long i = 0; i < RES_FUZZ_ITERATIONS; ++i) {
        const std::string text = files.next();
        const auto r = profile_from_toml(text);
        std::string why;
        if (r.ok) why = broken_promise(r.profile, r.warnings);
        else if (r.errors.size() != 1 || !is_clean_line(r.errors[0])) why = "refused without one clean reason";
        if (!why.empty()) FAIL("iteration ", i, ": ", why, "\n", text);
        loaded += r.ok;
        bands += r.profile.eq.bands.size();
    }
    MESSAGE(RES_FUZZ_ITERATIONS, " files, ", loaded, " loaded, ", bands, " bands");
    CHECK(loaded > RES_FUZZ_ITERATIONS / 5u);
}

namespace {

template <class Work>
double seconds(Work work) {
    const auto start = std::chrono::steady_clock::now();
    work();
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
}
// How much longer one takes than the other. Something else on the machine can disturb a
// measurement, so a high value has to come up five times.
template <class A, class B>
double time_ratio(A a, B b, double most) {
    double ratio = HUGE_VAL;
    for (int i = 0; i < 5 && ratio >= most; ++i) ratio = std::min(ratio, seconds(a) / seconds(b));
    return ratio;
}

// Whole copies of `piece`, up to `size` bytes, between `start` and `end`. A % in it becomes a number that counts up.
std::string filled(const std::string& start, const std::string& piece, const std::string& end, std::size_t size) {
    std::string out = start;
    for (std::size_t n = 0; out.size() + piece.size() + 8 + end.size() <= size; ++n)
        for (const char c : piece) {
            if (c == '%') out += std::to_string(n);
            else out += c;
        }
    return out + end;
}

} // namespace

// U3: one line of "Q1Q1Q1..." took time proportional to the square of its length, 27 s for 4 MB.
TEST_CASE("hostile files: the time grows with the size, not with its square") {
    constexpr std::size_t kLarge = 256 * 1024, kTimes = 32, kSmall = kLarge / kTimes;
    constexpr double kMost = 10.0; // the same bytes in one piece instead of 32; the square would give 32
    double worst = 0;
    std::string worst_case;
#ifdef NDEBUG
    double slowest_full = 0;
    std::string slowest_case;
#endif
    const auto note = [](double v, const std::string& name, double& most, std::string& which) {
        if (v > most) { most = v; which = name; }
    };

    // The longest line there may be, against 32 short ones with the same content.
    for (const std::string start : {"Filter: ON PK ", "Filter: ON LSC ", "Preamp: ", "Channel: ", "Device: "}) {
        for (const char* piece : {"Q1", "Q 1 ", "q1", "Fc 1.000 Hz ", "Fc1Hz", "gain 1 db ", "T60", "x ", "1\xC2\xA0", "a;", " "}) {
            const std::string name = start + piece + piece;
            const std::string one = filled(start, piece, "\n", limits::kMaxLineBytes), small = filled(start, piece, "\n", limits::kMaxLineBytes / kTimes);
            std::string many;
            while (many.size() < one.size()) many += small;
            const double ratio = time_ratio([&] { import_equalizer_apo(one); }, [&] { import_equalizer_apo(many); }, kMost);
            CAPTURE(name);
            CHECK(ratio < kMost);
            note(ratio, name, worst, worst_case);
#ifdef NDEBUG
            if (start != "Filter: ON PK ") continue;
            std::string full;
            while (full.size() + one.size() <= limits::kMaxFileBytes) full += one;
            note(seconds([&] { import_equalizer_apo(full); }), name, slowest_full, slowest_case);
#endif
        }
    }
    struct Case { const char *start, *piece, *end; };
    const Case cases[] = {
        {"", "k% = 1\n", ""}, {"", "a%.b = 1\na%.c = 1\n", ""}, {"", "a.b.c% = 1\n", ""}, {"", "[t%]\n", ""}, {"", "[t%.a]\n[t%]\n", ""},
        {"", "[[t%]]\n[[t%]]\n", ""}, {"", "[[a]]\n[a.b]\n", ""}, {"", "[[eq.band]]\nx=1\n", ""}, {"[eq]\n", "k% = 1\n", ""}, {"", "# x\n", ""},
        {"a = [", "1,", "]"}, {"a = [", "{a=1},", "]"}, {"[eq]\ncomments = [", "'a',", "]"}, {"[eq]\nband = [", "{},", "]"}, {"a = {", "k%=1,", "z=1}"},
        {"name = \"", "\\n", "\""}, {"name = \"\"\"", "\\\n", "\"\"\""}, {"name = \"\"\"", "\"\"a", "\"\"\""}, {"name = \"\"\"\\", " \n", "\"\"\""}, {"name = '", "\xC3\xA9", "'"},
        {"a = ", "1_1", ""}, {"a = 1.", "1", ""}, {"a = 2020-01-01", "_", ""}, {"", "a.", "a = 1"}, {"a = ", "[", ""}, {"a = [", "\n", "]"}, {"", "\"", ""},
    };
    for (const auto& c : cases) {
        const std::string head = std::string("schema = 1\n") + c.start, end = std::string(c.end) + "\n", name = std::string(c.start) + c.piece + c.piece;
        const std::string large = filled(head, c.piece, end, kLarge), small = filled(head, c.piece, end, kSmall);
        const auto small_ones = [&] { for (std::size_t i = 0; i < kTimes; ++i) profile_from_toml(small); };
        const double ratio = time_ratio([&] { profile_from_toml(large); }, small_ones, kMost);
        CAPTURE(name);
        CHECK(ratio < kMost);
        note(ratio, name, worst, worst_case);
#ifdef NDEBUG
        const std::string full = filled(head, c.piece, end, limits::kMaxFileBytes);
        note(seconds([&] { profile_from_toml(full); }), name, slowest_full, slowest_case);
#endif
    }
    MESSAGE("worst ratio ", worst, " for ", worst_case);
#ifdef NDEBUG
    // The limit is about a second. The rest is room for a busy or slow machine.
    MESSAGE("slowest file of 4 MB: ", slowest_full, " s, ", slowest_case);
    CHECK(slowest_full < 4.0);
#endif
}
