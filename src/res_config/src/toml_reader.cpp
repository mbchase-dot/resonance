#include "toml_reader.hpp"

#include <algorithm>
#include <charconv>
#include <initializer_list>
#include <limits>
#include <system_error>
#include <utility>

#include "detail.hpp"

namespace res::config::detail {

TomlValue::TomlValue(Kind k) : kind(k) {}
TomlValue::TomlValue(TomlValue&&) noexcept = default;
TomlValue& TomlValue::operator=(TomlValue&&) noexcept = default;
TomlValue::~TomlValue() = default;

const TomlValue* TomlTable::get(std::string_view name) const {
    const auto it = fields.find(name);
    return it == fields.end() ? nullptr : &it->second;
}

namespace {

using Kind = TomlValue::Kind;
using Origin = TomlTable::Origin;

struct SyntaxError {
    std::size_t at;
    std::string what;
};

bool is_digit(char c) { return c >= '0' && c <= '9'; }
bool is_letter(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
bool is_name_char(char c) { return is_letter(c) || is_digit(c) || c == '_' || c == '-'; }
// Control characters that may not appear anywhere, even in texts and comments. Line breaks
// are among them: the places where they are allowed look for them first.
bool is_forbidden(char c) { return (static_cast<unsigned char>(c) < 0x20 && c != '\t') || c == 0x7F; }

// The value of a digit in any base up to 16, or 16.
unsigned digit_value(char c) {
    if (is_digit(c)) return static_cast<unsigned>(c - '0');
    if (c >= 'a' && c <= 'f') return static_cast<unsigned>(c - 'a') + 10;
    if (c >= 'A' && c <= 'F') return static_cast<unsigned>(c - 'A') + 10;
    return 16;
}

// Moves the digits at the start of `s` to `out`. Between two digits there may be one "_".
// Returns false if there is no digit, or a "_" in any other place.
bool take_digits(std::string_view& s, unsigned base, std::string& out) {
    std::size_t n = 0;
    while (n < s.size()) {
        if (digit_value(s[n]) < base) out += s[n];
        else if (s[n] != '_' || n == 0 || s[n - 1] == '_') break;
        ++n;
    }
    const bool ok = n > 0 && s[n - 1] != '_';
    s.remove_prefix(n);
    return ok;
}

// Reads two digits and checks their range.
bool take_two(std::string_view& s, int lo, int hi) {
    if (s.size() < 2 || !is_digit(s[0]) || !is_digit(s[1])) return false;
    const int v = (s[0] - '0') * 10 + (s[1] - '0');
    s.remove_prefix(2);
    return v >= lo && v <= hi;
}
bool take_char(std::string_view& s, char c) {
    if (s.empty() || s.front() != c) return false;
    s.remove_prefix(1);
    return true;
}

// "1979-05-27"
bool take_date(std::string_view& s) {
    if (s.size() < 4 || !std::all_of(s.begin(), s.begin() + 4, is_digit)) return false;
    const int year = (s[0] - '0') * 1000 + (s[1] - '0') * 100 + (s[2] - '0') * 10 + (s[3] - '0');
    const bool leap = (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
    s.remove_prefix(4);
    const std::string_view month = s.substr(0, 3); // "-05"
    if (!take_char(s, '-') || !take_two(s, 1, 12) || !take_char(s, '-')) return false;
    const bool is_short = month == "-04" || month == "-06" || month == "-09" || month == "-11";
    return take_two(s, 1, month == "-02" ? (leap ? 29 : 28) : is_short ? 30 : 31);
}
// "07:32:00" or "07:32:00.5"
bool take_time(std::string_view& s) {
    if (!take_two(s, 0, 23) || !take_char(s, ':') || !take_two(s, 0, 59) || !take_char(s, ':') || !take_two(s, 0, 59))
        return false;
    if (!take_char(s, '.')) return true;
    std::size_t n = 0;
    while (n < s.size() && is_digit(s[n])) ++n;
    s.remove_prefix(n);
    return n > 0;
}
// A date, a time, or a date and time with or without an offset from UTC.
bool is_date_time(std::string_view s) {
    if (s.size() > 2 && s[2] == ':') return take_time(s) && s.empty();
    if (!take_date(s)) return false;
    if (s.empty()) return true;
    if (!take_char(s, 'T') && !take_char(s, 't') && !take_char(s, ' ')) return false;
    if (!take_time(s)) return false;
    if (s.empty() || s == "Z" || s == "z") return true;
    return (take_char(s, '+') || take_char(s, '-')) && take_two(s, 0, 23) && take_char(s, ':') && take_two(s, 0, 59) && s.empty();
}

class Reader {
public:
    explicit Reader(std::string_view text) : text_(text) {}

    std::unique_ptr<TomlTable> file() {
        auto root = std::make_unique<TomlTable>(Origin::Header);
        TomlTable* current = root.get();
        skip_to_content();
        while (!at_end()) {
            if (peek() == '[') current = &header(*root);
            else name_and_value(*current, 0);
            skip_spaces();
            if (!at_end() && peek() != '#' && !at_line_break()) fail("expected the end of the line, not " + here());
            skip_to_content();
        }
        return root;
    }

private:
    [[noreturn]] void fail(std::string what) const { fail_at(pos_, std::move(what)); }
    [[noreturn]] void fail_at(std::size_t at, std::string what) const { throw SyntaxError{at, std::move(what)}; }

    // --- characters ---

    bool at_end() const { return pos_ >= text_.size(); }
    // The next character, or a zero byte at the end. (A zero byte in the file is never valid.)
    char peek() const { return at_end() ? '\0' : text_[pos_]; }
    bool next_is(std::string_view s) const { return text_.substr(pos_, s.size()) == s; }
    bool take(std::string_view s) {
        if (!next_is(s)) return false;
        pos_ += s.size();
        return true;
    }
    bool at_line_break() const { return next_is("\n") || next_is("\r\n"); }
    bool take_line_break() { return take("\n") || take("\r\n"); }
    void skip_spaces() {
        while (peek() == ' ' || peek() == '\t') ++pos_;
    }
    // What comes next, for messages.
    std::string here() const {
        if (at_end()) return "the end of the file";
        if (at_line_break()) return "the end of the line";
        std::size_t n = 1; // one character, or a whole word
        if (static_cast<unsigned char>(peek()) >= 0x80) {
            char32_t cp = 0;
            n = std::max<std::size_t>(decode_utf8(text_.substr(pos_), cp), 1);
        }
        while (n < 40 && is_name_char(peek()) && pos_ + n < text_.size() && is_name_char(text_[pos_ + n])) ++n;
        return quoted(text_.substr(pos_, n));
    }

    // Skips spaces, line breaks and comments.
    void skip_to_content() {
        for (;;) {
            skip_spaces();
            if (take("#")) {
                while (!at_end() && !at_line_break()) {
                    if (is_forbidden(peek())) fail("a comment contains a control character");
                    ++pos_;
                }
            }
            if (!take_line_break()) return;
        }
    }

    // --- names ---

    // One part of a name: bare, or in quotes.
    std::string name_part() {
        if (next_is("\"\"\"") || next_is("'''")) fail("a name can't be a text of several lines");
        if (peek() == '"') return basic_string();
        if (peek() == '\'') return literal_string();
        const std::size_t begin = pos_;
        while (is_name_char(peek())) ++pos_;
        if (pos_ == begin) {
            if (static_cast<unsigned char>(peek()) >= 0x80) fail("a name with " + here() + " in it must be in quotes");
            fail("expected a name, not " + here());
        }
        return std::string(text_.substr(begin, pos_ - begin));
    }
    // A whole name, "a" or "a.b.c", and the spaces after it.
    std::vector<std::string> name() {
        std::vector<std::string> parts;
        do {
            if (parts.size() == kMaxTomlNameParts) fail("a name has too many parts");
            skip_spaces();
            parts.push_back(name_part());
            skip_spaces();
        } while (take("."));
        return parts;
    }

    // --- tables ---

    // A new table in `parent`, at the position that lower_bound() gave.
    template <class Position>
    static TomlTable& add_table(TomlTable& parent, Position at, std::string&& called, Origin origin) {
        TomlValue v(Kind::Table);
        v.table = std::make_unique<TomlTable>(origin);
        return *parent.fields.emplace_hint(at, std::move(called), std::move(v))->second.table;
    }

    // [a.b] or [[a.b]]. Returns the table that the lines below it belong to.
    TomlTable& header(TomlTable& root) {
        const std::size_t line = pos_;
        const bool list = take("[[");
        if (!list) take("[");
        std::vector<std::string> parts = name();
        if (!take(list ? "]]" : "]")) fail(std::string("expected ") + (list ? "]]" : "]") + " after the name, not " + here());

        TomlTable* table = &root;
        for (std::size_t i = 0; i + 1 < parts.size(); ++i) {
            const auto it = table->fields.lower_bound(parts[i]);
            if (it == table->fields.end() || it->first != parts[i]) {
                table = &add_table(*table, it, std::move(parts[i]), Origin::Parent);
            } else if (it->second.kind == Kind::Table && it->second.table->origin != Origin::Inline) {
                table = it->second.table.get();
            } else if (it->second.from_headers) {
                table = it->second.items.back().table.get(); // [[a]] then [a.b]: the last "a"
            } else {
                fail_at(line, quoted(parts[i]) + " already has a value, it can't be a table as well");
            }
        }

        std::string& last = parts.back();
        const auto it = table->fields.lower_bound(last);
        const bool exists = it != table->fields.end() && it->first == last;
        if (list) {
            if (exists && !it->second.from_headers) fail_at(line, quoted(last) + " is already used for something else");
            TomlValue element(Kind::Table);
            element.table = std::make_unique<TomlTable>(Origin::Header);
            TomlTable& result = *element.table;
            if (exists) {
                it->second.items.push_back(std::move(element));
            } else {
                TomlValue array(Kind::Array);
                array.from_headers = true;
                array.items.push_back(std::move(element));
                table->fields.emplace_hint(it, std::move(last), std::move(array));
            }
            return result;
        }
        if (!exists) return add_table(*table, it, std::move(last), Origin::Header);
        if (it->second.kind != Kind::Table || it->second.table->origin != Origin::Parent)
            fail_at(line, quoted(last) + " is defined a second time");
        it->second.table->origin = Origin::Header;
        return *it->second.table;
    }

    // name = value
    void name_and_value(TomlTable& into, int depth) {
        const std::size_t begin = pos_;
        std::vector<std::string> parts = name();
        if (!take("=")) fail("expected = after the name, not " + here());
        skip_spaces();

        TomlTable* table = &into;
        for (std::size_t i = 0; i + 1 < parts.size(); ++i) {
            const auto it = table->fields.lower_bound(parts[i]);
            if (it == table->fields.end() || it->first != parts[i]) {
                table = &add_table(*table, it, std::move(parts[i]), Origin::Dotted);
                continue;
            }
            table = it->second.table.get(); // null if it isn't a table
            if (!table || (table->origin != Origin::Dotted && table->origin != Origin::Parent))
                fail_at(begin, quoted(parts[i]) + " is already defined and can't be added to here");
            table->origin = Origin::Dotted;
        }
        // Nothing in the value can add to `table`, so the position stays right.
        const auto it = table->fields.lower_bound(parts.back());
        if (it != table->fields.end() && it->first == parts.back())
            fail_at(begin, quoted(parts.back()) + " is defined a second time");
        table->fields.emplace_hint(it, std::move(parts.back()), value(depth));
    }

    // --- values ---

    TomlValue value(int depth) {
        const char c = peek();
        if (c == '[' || c == '{') {
            if (depth == kMaxTomlNesting) fail("lists or tables are nested too deeply");
            return c == '[' ? array(depth + 1) : inline_table(depth + 1);
        }
        if (c == '"' || c == '\'') {
            TomlValue v(Kind::String);
            if (next_is("\"\"\"") || next_is("'''")) v.text = multi_line_string(c);
            else v.text = c == '"' ? basic_string() : literal_string();
            return v;
        }
        return plain_value();
    }

    // [1, 2, 3], over several lines if it likes.
    TomlValue array(int depth) {
        TomlValue v(Kind::Array);
        ++pos_;
        for (;;) {
            skip_to_content();
            if (take("]")) return v;
            v.items.push_back(value(depth));
            skip_to_content();
            if (!take(",") && peek() != ']') fail("expected , or ] in the list, not " + here());
        }
    }

    // {a = 1, b = 2}, on one line.
    TomlValue inline_table(int depth) {
        TomlValue v(Kind::Table);
        v.table = std::make_unique<TomlTable>(Origin::Header);
        ++pos_;
        skip_spaces();
        if (!take("}")) {
            do {
                name_and_value(*v.table, depth);
                skip_spaces();
            } while (take(","));
            if (!take("}")) fail("expected , or } in the table, not " + here());
        }
        v.table->origin = Origin::Inline;
        return v;
    }

    // true, a number, or a date: everything that isn't in quotes or brackets.
    TomlValue plain_value() {
        const std::size_t begin = pos_;
        const auto take_word = [&] {
            while (is_name_char(peek()) || peek() == '+' || peek() == '.' || peek() == ':') ++pos_;
        };
        take_word();
        // "1979-05-27 07:32:00": the only value with a space in it.
        std::string_view date = text_.substr(begin, pos_ - begin);
        if (take_date(date) && date.empty() && peek() == ' ' && pos_ + 1 < text_.size() && is_digit(text_[pos_ + 1])) {
            ++pos_;
            take_word();
        }
        const std::string_view word = text_.substr(begin, pos_ - begin);
        if (word.empty()) fail("expected a value, not " + here() + " (a text must be in quotes)");

        if (word == "true" || word == "false") {
            TomlValue v(Kind::Boolean);
            v.boolean = word == "true";
            return v;
        }
        if (is_date_time(word)) return TomlValue(Kind::DateTime);
        return number(word, begin);
    }

    TomlValue number(std::string_view word, std::size_t begin) const {
        const auto bad = [&](const char* what) { fail_at(begin, quoted(word) + what); };
        std::string_view rest = word;
        std::string digits;

        for (const auto& [prefix, base] : {std::pair("0x", 16), std::pair("0o", 8), std::pair("0b", 2)}) {
            if (rest.substr(0, 2) != prefix) continue;
            rest.remove_prefix(2);
            if (!take_digits(rest, static_cast<unsigned>(base), digits) || !rest.empty()) bad(" is not a value");
            return integer(digits, base, begin, word);
        }

        const bool negative = take_char(rest, '-');
        if (!negative) take_char(rest, '+');
        if (rest == "inf" || rest == "nan") {
            TomlValue v(Kind::Float);
            v.number = rest == "inf" ? std::numeric_limits<double>::infinity() : std::numeric_limits<double>::quiet_NaN();
            if (negative) v.number = -v.number;
            return v;
        }

        if (negative) digits += '-';
        const std::size_t first = digits.size();
        if (!take_digits(rest, 10, digits)) bad(is_letter(word.front()) ? " is not a value (a text must be in quotes; true and false are in small letters)" : " is not a value");
        if (digits[first] == '0' && digits.size() > first + 1) bad(": a number can't start with a zero");
        if (rest.empty()) return integer(digits, 10, begin, word);
        if (take_char(rest, '.')) {
            digits += '.';
            if (!take_digits(rest, 10, digits)) bad(" is not a number: there must be a digit after the point");
        }
        if (take_char(rest, 'e') || take_char(rest, 'E')) {
            digits += 'e';
            if (take_char(rest, '-')) digits += '-';
            else take_char(rest, '+');
            if (!take_digits(rest, 10, digits)) bad(" is not a number: there must be a digit after the e");
        }
        if (!rest.empty()) bad(" is not a value");
        TomlValue v(Kind::Float);
        const auto r = std::from_chars(digits.data(), digits.data() + digits.size(), v.number);
        if (r.ec != std::errc{} || r.ptr != digits.data() + digits.size()) bad(" is too large or too small a number");
        return v;
    }

    TomlValue integer(const std::string& digits, int base, std::size_t begin, std::string_view word) const {
        TomlValue v(Kind::Integer);
        const auto r = std::from_chars(digits.data(), digits.data() + digits.size(), v.integer, base);
        if (r.ec != std::errc{} || r.ptr != digits.data() + digits.size()) fail_at(begin, quoted(word) + " is too large a number");
        return v;
    }

    // --- texts ---

    // 'as it is'
    std::string literal_string() {
        const std::size_t begin = ++pos_;
        while (peek() != '\'') character_in_line(begin);
        return std::string(text_.substr(begin, pos_++ - begin));
    }

    // "with \"escapes\""
    std::string basic_string() {
        std::string out;
        const std::size_t begin = ++pos_;
        while (peek() != '"') {
            if (peek() == '\\') {
                escape(out);
            } else {
                out += peek();
                character_in_line(begin);
            }
        }
        ++pos_;
        return out;
    }

    // Moves past one ordinary character of a text that must end on its line.
    void character_in_line(std::size_t begin) {
        if (at_end() || at_line_break()) fail_at(begin, "the text has no closing quote on the same line");
        if (is_forbidden(peek())) fail("a text contains a control character");
        ++pos_;
    }

    // """...""" or '''...'''
    std::string multi_line_string(char quote) {
        const std::size_t begin = pos_;
        const std::string end(3, quote);
        pos_ += 3;
        take_line_break(); // one right after the opening quotes doesn't count
        std::string out;
        for (;;) {
            if (at_end()) fail_at(begin, "the text has no closing quotes");
            if (take(end)) {
                // Up to two quotes may stand just before the closing ones.
                for (int i = 0; i < 2 && peek() == quote; ++i, ++pos_) out += quote;
                return out;
            }
            if (take_line_break()) {
                out += '\n';
            } else if (peek() == '\\' && quote == '"') {
                if (!skip_line_end_escape()) escape(out);
            } else {
                if (is_forbidden(peek())) fail("a text contains a control character");
                out += peek();
                ++pos_;
            }
        }
    }

    // A \ at the end of a line: the line break and all spaces and line breaks after it don't
    // count. Returns false, without moving, if this \ is something else.
    bool skip_line_end_escape() {
        std::size_t n = pos_ + 1;
        while (n < text_.size() && (text_[n] == ' ' || text_[n] == '\t')) ++n;
        const std::string_view after = text_.substr(n, 2);
        if (after.substr(0, 1) != "\n" && after != "\r\n") return false;
        pos_ = n;
        do {
            skip_spaces();
        } while (take_line_break());
        return true;
    }

    static constexpr const char* kBackslashHint = "; write \\\\ for a backslash, or put the text in single quotes";
    // \n, \u00E9 and so on.
    void escape(std::string& out) {
        const std::size_t begin = pos_++;
        const char c = peek();
        int digits = 0;
        switch (c) {
        case 'b': out += '\b'; break;
        case 't': out += '\t'; break;
        case 'n': out += '\n'; break;
        case 'f': out += '\f'; break;
        case 'r': out += '\r'; break;
        case '"': out += '"'; break;
        case '\\': out += '\\'; break;
        case 'u': digits = 4; break;
        case 'U': digits = 8; break;
        default: fail_at(begin, "a text contains \\ followed by " + here() + kBackslashHint);
        }
        ++pos_;
        if (digits == 0) return;
        char32_t cp = 0;
        for (int i = 0; i < digits; ++i, ++pos_) {
            const unsigned v = digit_value(peek());
            if (v > 15) fail_at(begin, std::string("\\") + c + " must be followed by " + std::to_string(digits) + " hexadecimal digits" + kBackslashHint);
            cp = cp << 4 | v;
        }
        if (cp > 0x10FFFF || (cp >= 0xD800 && cp < 0xE000)) fail_at(begin, "a text contains a character code that doesn't exist");
        append_utf8(out, cp);
    }

    std::string_view text_;
    std::size_t pos_ = 0;
};

std::size_t line_of(std::string_view text, std::size_t at) {
    const auto end = text.begin() + static_cast<std::ptrdiff_t>(std::min(at, text.size()));
    return static_cast<std::size_t>(std::count(text.begin(), end, '\n')) + 1;
}

} // namespace

std::unique_ptr<TomlTable> read_toml(std::string_view text, std::string& error) {
    if (text.substr(0, 3) == "\xEF\xBB\xBF") text.remove_prefix(3); // byte order mark
    if (const auto good = valid_utf8_length(text); good < text.size()) {
        error = "line " + std::to_string(line_of(text, good)) + ": the text is not UTF-8";
        return nullptr;
    }
    try {
        return Reader(text).file();
    } catch (const SyntaxError& e) {
        error = "line " + std::to_string(line_of(text, e.at)) + ": " + e.what;
        return nullptr;
    }
}

} // namespace res::config::detail
