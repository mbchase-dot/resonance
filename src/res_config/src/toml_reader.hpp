#pragma once
// Reads TOML 1.0 (https://toml.io/en/v1.0.0) from files we don't trust. toml++ only writes
// profiles: its parser assumes things about the text that a file can break, even a valid one
// ("""\ followed by an accented letter on the next line), and then behaviour is undefined.
//
// Why no file can end the program or run for long in here:
//  - The text is read once, from left to right, through peek() and take(), which check for the
//    end. Every loop takes at least one character per round. Nothing is assumed about the
//    text and never checked, so there are no assertions.
//  - The first mistake ends the reading with one exception, caught in read_toml(). No function
//    on the way is noexcept.
//  - Only lists and inline tables call back into the reader, at most kMaxTomlNesting deep. A
//    name has at most kMaxTomlNameParts parts, so the tree isn't deep to free either.
//  - Tables are sorted maps and are changed only in the place that the current line names.
//
// Everything in TOML 1.0 is read, apart from those two limits and numbers that don't fit in 64
// bits. Dates and times are checked but their value is not kept: no profile field is one.

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace res::config::detail {

inline constexpr int kMaxTomlNesting = 16;           // lists and inline tables inside each other
inline constexpr std::size_t kMaxTomlNameParts = 9;  // in "a.b.c"; profiles need 2

struct TomlTable;

struct TomlValue {
    enum class Kind : std::uint8_t { Boolean, Integer, Float, String, DateTime, Array, Table };

    explicit TomlValue(Kind k = Kind::Boolean);
    TomlValue(TomlValue&&) noexcept;
    TomlValue& operator=(TomlValue&&) noexcept;
    ~TomlValue();

    Kind kind;
    bool boolean = false;
    bool from_headers = false;         // Array: made by [[name]] lines, so another one can add to it
    std::int64_t integer = 0;
    double number = 0.0;               // Float: can be infinite or NaN
    std::string text;                  // String: valid UTF-8, can hold any character
    std::vector<TomlValue> items;      // Array
    std::unique_ptr<TomlTable> table;  // Table: never null then
};

struct TomlTable {
    // What made the table decides who may add to it.
    enum class Origin : std::uint8_t {
        Header,    // [name], [[name]], or the file itself: closed once the next header starts
        Parent,    // only mentioned so far, as "a" in [a.b]: a later line can still define it
        Dotted,    // "a" in a.b = 1: more a.c = 2 lines may follow
        Inline,    // {...}: complete
    };

    explicit TomlTable(Origin o) : origin(o) {}
    const TomlValue* get(std::string_view name) const;  // nullptr if there is none

    Origin origin;
    std::map<std::string, TomlValue, std::less<>> fields;
};

// Reads a whole file. Returns nullptr if it isn't valid TOML; `error` then says what is wrong,
// as one clean line that starts with the line number.
std::unique_ptr<TomlTable> read_toml(std::string_view text, std::string& error);

} // namespace res::config::detail
