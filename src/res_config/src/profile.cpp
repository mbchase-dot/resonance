#include "res/config/profile.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <exception>
#include <initializer_list>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <utility>

#include "detail.hpp"
#include "res/config/limits.hpp"

// toml++ settings for files we don't trust. It is only used in this file.
//  - Profiles nest 3 deep. The parser and its tree are recursive, so a low limit protects
//    the stack.
//  - toml++ 3.4 states some things about its input as assertions that a broken file can
//    violate ("[[[" does). Its release build turns them into promises to the compiler, which
//    is undefined behaviour. Here a failed assertion is an exception, and the file is refused.
namespace {
[[noreturn]] void toml_assertion_failed() { throw std::runtime_error("the file is not valid TOML"); }
} // namespace
#define TOML_MAX_NESTED_VALUES 16
#include <toml++/impl/preprocessor.hpp>
#undef TOML_ASSERT
#undef TOML_ASSERT_ASSUME
#define TOML_ASSERT(expr) ((expr) ? static_cast<void>(0) : toml_assertion_failed())
#define TOML_ASSERT_ASSUME(expr) TOML_ASSERT(expr)
#include <toml++/toml.hpp>

namespace res::config {

using namespace detail;

namespace {

toml::array string_array(const std::vector<std::string>& v) {
    std::vector<std::string> lines;
    LineKeeper keeper(lines);
    for (const auto& s : v) keeper.add(s);
    toml::array a;
    for (const auto& s : lines) a.push_back(s);
    return a;
}

std::string name_text(std::string_view s) { return clean_line(s, limits::kMaxNameBytes); }

const char* channel_text(ChannelTarget c) {
    switch (c) {
    case ChannelTarget::Left: return "L";
    case ChannelTarget::Right: return "R";
    case ChannelTarget::All: break;
    }
    return "all";
}

// The line of the first key with more than kMaxDots dots ("a.b.c..."), or 0. toml++ builds
// one table per dot and frees them recursively, so a long enough key overflows the stack.
// Follows just enough TOML to tell keys from strings and comments.
std::size_t deep_key_line(std::string_view text) {
    constexpr int kMaxDots = 8;
    std::size_t line = 1;
    int dots = 0;
    for (std::size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        if (c == '#') { // comment: up to the end of the line
            while (i + 1 < text.size() && text[i + 1] != '\n') ++i;
        } else if (c == '"' || c == '\'') {
            const std::string_view rest = text.substr(i);
            const bool multi = rest.size() >= 3 && rest[1] == c && rest[2] == c;
            i += multi ? 3 : 1;
            for (; i < text.size(); ++i) {
                if (text[i] == '\n') {
                    ++line;
                    if (!multi) break; // not allowed in TOML; the parser will say so
                } else if (text[i] == '\\' && c == '"') {
                    if (i + 1 < text.size() && text[i + 1] == '\n') ++line;
                    ++i;
                } else if (text[i] == c) {
                    if (!multi) break;
                    if (i + 2 < text.size() && text[i + 1] == c && text[i + 2] == c) {
                        i += 2;
                        while (i + 1 < text.size() && text[i + 1] == c) ++i; // quotes just before the end
                        break;
                    }
                }
            }
        } else if (c == '\n') {
            ++line;
            dots = 0;
        } else if (c == '=' || c == ',' || c == '[' || c == ']' || c == '{' || c == '}') {
            dots = 0;
        } else if (c == '.' && ++dots > kMaxDots) {
            return line;
        }
    }
    return 0;
}

// Reads the fields of one table. A field that is missing keeps its default; one with the
// wrong type, or not a finite number, is reported and keeps its default too.
class Fields {
public:
    Fields(const toml::table& t, std::string where, Warnings& warnings)
        : t_(t), where_(std::move(where)), warnings_(warnings) {}

    void warn(const std::string& text) const { warnings_.add(where_ + ": " + text); }

    // Reports fields we don't know: most likely a typing mistake.
    void check_names(std::initializer_list<std::string_view> known) const {
        for (const auto& field : t_) {
            const std::string_view key = field.first.str();
            if (std::find(known.begin(), known.end(), key) == known.end()) warn("unknown field " + quoted(key) + " ignored");
        }
    }

    bool has(std::string_view key) const { return t_.contains(key); }

    std::optional<double> number(std::string_view key) const {
        const auto* n = t_.get(key);
        if (!n) return std::nullopt;
        if (const auto* i = n->as_integer()) return static_cast<double>(i->get());
        if (const auto* f = n->as_floating_point(); f && std::isfinite(f->get())) return f->get();
        warn(std::string(key) + " is not a number");
        return std::nullopt;
    }
    // A number that is moved into [lo, hi].
    double number(std::string_view key, double fallback, double lo, double hi, std::string_view unit) const {
        auto v = number(key);
        if (!v) {
            if (has(key)) warn(std::string(key) + ": using " + short_number(fallback) + std::string(unit));
            return fallback;
        }
        const double from = *v;
        if (clamp_to(*v, lo, hi)) warn(clamp_note(key, from, lo, hi, *v, unit));
        return *v;
    }
    bool boolean(std::string_view key, bool fallback) const {
        const auto* n = t_.get(key);
        if (!n) return fallback;
        if (const auto* b = n->as_boolean()) return b->get();
        warn(std::string(key) + " is not true or false, using " + (fallback ? "true" : "false"));
        return fallback;
    }
    std::string text(std::string_view key, std::string fallback) const {
        const auto* n = t_.get(key);
        if (!n) return fallback;
        const auto* s = n->as_string();
        if (!s) {
            warn(std::string(key) + " is not text");
            return fallback;
        }
        std::string clean = name_text(s->get());
        if (clean != s->get()) warn(std::string(key) + ": line breaks, control characters or extra length removed");
        return clean;
    }
    void lines(std::string_view key, std::vector<std::string>& out) const {
        const auto* n = t_.get(key);
        if (!n) return;
        const auto* a = n->as_array();
        if (!a) { warn(std::string(key) + " is not a list of texts"); return; }
        LineKeeper keeper(out);
        for (const auto& item : *a) {
            if (const auto* s = item.as_string()) keeper.add(s->get());
            else warn(std::string(key) + ": an entry is not text, ignored");
        }
        if (keeper.dropped() > 0) warn(std::string(key) + ": " + std::to_string(keeper.dropped()) + " lines too many, left out");
    }
    // A sub-table, or nullptr.
    const toml::table* table(std::string_view key) const {
        const auto* n = t_.get(key);
        if (n && !n->is_table()) warn(std::string(key) + " is not a table, ignored");
        return n ? n->as_table() : nullptr;
    }
    const toml::array* tables(std::string_view key) const {
        const auto* n = t_.get(key);
        if (n && !n->is_array()) warn(std::string(key) + " is not a list, ignored (write [[" + where_ + "." + std::string(key) + "]])");
        return n ? n->as_array() : nullptr;
    }

private:
    const toml::table& t_;
    std::string where_;
    Warnings& warnings_;
};

// Reads one [[eq.band]]. Nothing if it can't be used.
std::optional<EqBand> read_band(const Fields& f) {
    f.check_names({"type", "freq_hz", "gain_db", "q", "bw_oct", "slope_db", "enabled", "channel", "corner"});
    const auto ignored = [&](const std::string& why) {
        f.warn(why + "; band ignored");
        return std::nullopt;
    };
    EqBand b;
    const std::string token = f.text("type", {});
    if (!filter_type_from_token(token, b.type, b.type_token)) return ignored("unknown type " + quoted(token));
    const auto freq = f.number("freq_hz");
    if (!freq) return ignored("it needs a frequency (freq_hz)");
    b.freq_hz = *freq;
    const auto gain = f.number("gain_db");
    if (has_gain(b.type)) {
        if (!gain) return ignored("it needs a gain (gain_db)");
        b.gain_db = *gain;
    } else if (gain && *gain != 0.0) {
        f.warn("gain_db ignored, " + b.type_token + " filters have none");
    }

    // The width: at most one of three fields. One that is there but unusable must not turn
    // into the type's default width.
    b.width_kind = WidthKind::Default;
    b.width = 0.0;
    const std::pair<const char*, WidthKind> widths[] = {
        {"q", WidthKind::Q}, {"bw_oct", WidthKind::BandwidthOct}, {"slope_db", WidthKind::ShelfSlopeDb}};
    for (const auto& [key, kind] : widths) {
        if (!f.has(key)) continue;
        const auto v = f.number(key);
        if (!v) return ignored("its width can't be read");
        if (b.width_kind != WidthKind::Default) {
            f.warn(std::string(key) + " ignored, the band already has a width");
            continue;
        }
        b.width_kind = kind;
        b.width = *v;
    }

    b.enabled = f.boolean("enabled", true);
    const std::string ch = f.text("channel", "all");
    if (iequals(ch, "L")) b.channel = ChannelTarget::Left;
    else if (iequals(ch, "R")) b.channel = ChannelTarget::Right;
    else if (!iequals(ch, "all")) f.warn("unknown channel " + quoted(ch) + ", using all");
    b.corner_freq = f.boolean("corner", is_shelf(b.type) && b.width_kind != WidthKind::Default && b.type_token.back() != 'C');

    std::string problem;
    std::vector<std::string> notes;
    if (!check_band(b, problem, notes)) return ignored(problem);
    for (const auto& n : notes) f.warn(n);
    return b;
}

} // namespace

std::string profile_to_toml(const Profile& p) {
    toml::table root;
    root.insert("schema", Profile::kSchema);
    root.insert("name", name_text(p.name));
    if (p.has_device) {
        root.insert("device", toml::table{{"endpoint_id", name_text(p.device.endpoint_id)},
                                          {"friendly_name", name_text(p.device.friendly_name)}});
    }

    toml::table eq;
    eq.insert("preamp_db", p.eq.preamp_db);
    eq.insert("comments", string_array(p.eq.comments));
    eq.insert("unsupported", string_array(p.eq.unsupported));
    toml::array bands;
    for (const auto& b : p.eq.bands) {
        toml::table t;
        t.insert("type", canonical_token(b));
        t.insert("freq_hz", b.freq_hz);
        if (has_gain(b.type)) t.insert("gain_db", b.gain_db);
        switch (b.width_kind) {
        case WidthKind::Q: t.insert("q", b.width); break;
        case WidthKind::BandwidthOct: t.insert("bw_oct", b.width); break;
        case WidthKind::ShelfSlopeDb: t.insert("slope_db", b.width); break;
        case WidthKind::Default: break;
        }
        t.insert("enabled", b.enabled);
        t.insert("channel", channel_text(b.channel));
        if (is_shelf(b.type)) t.insert("corner", b.corner_freq);
        bands.push_back(std::move(t));
    }
    eq.insert("band", std::move(bands));
    root.insert("eq", std::move(eq));

    root.insert("limiter", toml::table{{"enabled", p.limiter.enabled},
                                       {"ceiling_db", p.limiter.ceiling_db},
                                       {"release_ms", p.limiter.release_ms}});
    std::ostringstream os;
    os << root << "\n";
    return os.str();
}

ProfileParse profile_from_toml(std::string_view text) {
    ProfileParse r;
    const auto refuse = [&r](std::string why) {
        r.errors.push_back(std::move(why));
        return r;
    };
    if (text.size() > limits::kMaxFileBytes)
        return refuse("the file is larger than " + std::to_string(limits::kMaxFileBytes / (1024 * 1024)) + " MB");
    if (const auto line = deep_key_line(text); line > 0)
        return refuse("line " + std::to_string(line) + ": a name has too many parts");

    toml::table root;
    try {
        root = toml::parse(text);
    } catch (const toml::parse_error& e) {
        std::ostringstream os;
        os << "line " << e.source().begin.line << ": " << clean_line(e.description(), 300);
        return refuse(os.str());
    } catch (const std::exception& e) {
        return refuse(e.what());
    }

    const auto* schema = root.get_as<std::int64_t>("schema");
    if (!schema) return refuse("missing 'schema' (it must be a whole number)");
    if (schema->get() > Profile::kSchema)
        return refuse("profile was written by a newer Resonance (schema " + std::to_string(schema->get()) + ")");
    if (schema->get() < 1) return refuse("'schema' must be 1");

    auto& p = r.profile;
    Warnings warnings(r.warnings);
    const Fields top(root, "profile", warnings);
    top.check_names({"schema", "name", "device", "eq", "limiter"});
    p.name = top.text("name", "Unnamed");

    if (const auto* t = top.table("device")) {
        const Fields f(*t, "device", warnings);
        f.check_names({"endpoint_id", "friendly_name"});
        p.has_device = true;
        p.device.endpoint_id = f.text("endpoint_id", {});
        p.device.friendly_name = f.text("friendly_name", {});
    }

    if (const auto* t = top.table("eq")) {
        const Fields f(*t, "eq", warnings);
        f.check_names({"preamp_db", "comments", "unsupported", "band"});
        p.eq.preamp_db = f.number("preamp_db", 0.0, limits::kPreampMinDb, limits::kPreampMaxDb, " dB");
        f.lines("comments", p.eq.comments);
        f.lines("unsupported", p.eq.unsupported);
        if (const auto* bands = f.tables("band")) {
            std::size_t idx = 0;
            for (const auto& node : *bands) {
                const std::string where = "eq.band " + std::to_string(++idx);
                const auto* bt = node.as_table();
                if (!bt) { warnings.add(where + ": not a table, ignored"); continue; }
                auto band = read_band(Fields(*bt, where, warnings));
                if (!band) continue;
                if (p.eq.bands.size() >= EqProfile::kMaxBands) {
                    warnings.add(where + ": more than " + std::to_string(EqProfile::kMaxBands) + " bands, ignored");
                    continue;
                }
                p.eq.bands.push_back(std::move(*band));
            }
        }
    }

    if (const auto* t = top.table("limiter")) {
        const Fields f(*t, "limiter", warnings);
        f.check_names({"enabled", "ceiling_db", "release_ms"});
        const LimiterSettings d;
        p.limiter.enabled = f.boolean("enabled", d.enabled);
        p.limiter.ceiling_db = f.number("ceiling_db", d.ceiling_db, limits::kCeilingMinDb, limits::kCeilingMaxDb, " dB");
        p.limiter.release_ms = f.number("release_ms", d.release_ms, limits::kReleaseMinMs, limits::kReleaseMaxMs, " ms");
    }
    warnings.finish();
    r.ok = true;
    return r;
}

} // namespace res::config
