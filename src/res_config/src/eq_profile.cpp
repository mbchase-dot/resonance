#include "res/config/eq_profile.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <numbers>
#include <optional>
#include <regex>

namespace res::config {

using dsp::FilterType;

namespace {

std::string_view trim(std::string_view s) {
    const auto b = s.find_first_not_of(" \t\r\n");
    if (b == std::string_view::npos) return {};
    const auto e = s.find_last_not_of(" \t\r\n");
    return s.substr(b, e - b + 1);
}

std::string lower(std::string_view s) {
    std::string out(s);
    for (auto& c : out) c = static_cast<char>((c >= 'A' && c <= 'Z') ? c - 'A' + 'a' : c);
    return out;
}

std::optional<double> parse_number(std::string s) {
    std::replace(s.begin(), s.end(), ',', '.');
    double v = 0.0;
    const char* first = s.data();
    if (!s.empty() && s[0] == '+') ++first;
    const auto [ptr, ec] = std::from_chars(first, s.data() + s.size(), v);
    if (ec != std::errc{} || ptr != s.data() + s.size() || !std::isfinite(v)) return std::nullopt;
    return v;
}

// Shortest text that reads back as the same double.
std::string fmt(double v) {
    char buf[32];
    const auto [ptr, ec] = std::to_chars(buf, buf + sizeof buf, v);
    return ec == std::errc{} ? std::string(buf, ptr) : std::string("0");
}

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

bool is_shelf(FilterType t) { return t == FilterType::LowShelf || t == FilterType::HighShelf; }
bool has_gain(FilterType t) { return t == FilterType::Peak || is_shelf(t); }

// Same patterns Equalizer APO uses, applied to the text after the type token.
const std::regex& re_freq() { static const std::regex r(R"(\s+Fc\s*([-+0-9.eE]+)\s*H\s*z)", std::regex::icase); return r; }
const std::regex& re_gain() { static const std::regex r(R"(\s+Gain\s*([-+0-9.eE]+)\s*dB)", std::regex::icase); return r; }
const std::regex& re_q() { static const std::regex r(R"(\s+Q\s*([-+0-9.eE]+))", std::regex::icase); return r; }
const std::regex& re_bw() { static const std::regex r(R"(\s+BW\s+Oct\s*([-+0-9.eE]+))", std::regex::icase); return r; }
const std::regex& re_slope() { static const std::regex r(R"(^\s*([-+0-9.eE]+)\s*dB)", std::regex::icase); return r; }

std::optional<double> find_number(const std::string& s, const std::regex& re) {
    std::smatch m;
    if (!std::regex_search(s, m, re)) return std::nullopt;
    return parse_number(m.str(1));
}

// Parses the parameters of a "Filter" command. Returns nullopt with `why` set on failure.
std::optional<EqBand> parse_filter(std::string params, std::string& why) {
    std::replace(params.begin(), params.end(), ',', '.');
    const std::string_view p = trim(params);
    EqBand b;
    std::size_t pos = 0;
    auto word = [&]() {
        while (pos < p.size() && (p[pos] == ' ' || p[pos] == '\t')) ++pos;
        const auto start = pos;
        while (pos < p.size() && std::isalpha(static_cast<unsigned char>(p[pos]))) ++pos;
        return std::string(p.substr(start, pos - start));
    };
    const std::string state = lower(word());
    if (state != "on" && state != "off") { why = "expected ON or OFF"; return std::nullopt; }
    b.enabled = state == "on";
    const std::string token = word();
    if (!filter_type_from_token(token, b.type, b.type_token)) {
        why = "filter type '" + token + "' is not supported";
        return std::nullopt;
    }
    const std::string rest(p.substr(pos));

    const auto fc = find_number(rest, re_freq());
    if (!fc || *fc <= 0) { why = "no frequency"; return std::nullopt; }
    b.freq_hz = *fc;

    if (has_gain(b.type)) {
        const auto g = find_number(rest, re_gain());
        if (!g) { why = "no gain"; return std::nullopt; }
        b.gain_db = *g;
    }

    b.width_kind = WidthKind::Default;
    b.width = 0.0;
    if (const auto q = find_number(rest, re_q())) { b.width_kind = WidthKind::Q; b.width = *q; }
    if (!is_shelf(b.type)) {
        if (const auto bw = find_number(rest, re_bw())) { b.width_kind = WidthKind::BandwidthOct; b.width = *bw; }
    } else if (const auto sl = find_number(rest, re_slope())) {
        b.width_kind = WidthKind::ShelfSlopeDb;
        b.width = *sl;
    }
    if (b.width_kind != WidthKind::Default && b.width <= 0) { why = "width must be positive"; return std::nullopt; }
    if (b.width_kind == WidthKind::Default && (b.type == FilterType::Peak || b.type == FilterType::AllPass)) {
        why = "no Q or bandwidth";
        return std::nullopt;
    }
    // Equalizer APO: LS/HS without the C suffix and with an explicit width use a corner
    // frequency (Behringer DCX2496 convention).
    if (is_shelf(b.type) && b.width_kind != WidthKind::Default) b.corner_freq = b.type_token.back() != 'C';
    return b;
}

std::string channel_name(ChannelTarget c) {
    switch (c) {
    case ChannelTarget::Left: return "L";
    case ChannelTarget::Right: return "R";
    case ChannelTarget::All: break;
    }
    return "all";
}

} // namespace

bool filter_type_from_token(std::string_view token, FilterType& type, std::string& canonical) {
    const std::string t = lower(token);
    for (const auto& info : kTypes) {
        if (lower(info.token) == t) {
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
    std::optional<ChannelTarget> scope = ChannelTarget::All; // nullopt: unsupported channel set
    std::size_t line_no = 0;
    auto keep = [&](std::string_view line, const std::string& why) {
        prof.unsupported.emplace_back(line);
        r.warnings.push_back("line " + std::to_string(line_no) + ": " + why + " (kept as a comment)");
    };

    while (!text.empty()) {
        const auto nl = text.find('\n');
        const std::string_view raw = text.substr(0, nl);
        text = nl == std::string_view::npos ? std::string_view{} : text.substr(nl + 1);
        ++line_no;
        const std::string_view line = trim(raw);
        if (line.empty()) continue;
        if (line.front() == '#') { prof.comments.emplace_back(trim(line.substr(1))); continue; }

        const auto colon = line.find(':');
        if (colon == std::string_view::npos) { keep(line, "not a command"); continue; }
        const std::string cmd = lower(trim(line.substr(0, colon)));
        const std::string params(trim(line.substr(colon + 1)));

        if (cmd == "preamp") {
            std::smatch m;
            static const std::regex re(R"(^([-+0-9.,eE]+)\s*dB)", std::regex::icase);
            std::optional<double> v;
            if (std::regex_search(params, m, re)) v = parse_number(m.str(1));
            if (!v) { keep(line, "preamp value not understood"); continue; }
            if (scope != ChannelTarget::All) { keep(line, "per-channel preamp is not supported"); continue; }
            prof.preamp_db += *v; // Equalizer APO sums multiple preamps
        } else if (cmd == "channel") {
            const std::string c = lower(params);
            if (c == "all" || c == "l r" || c == "1 2") scope = ChannelTarget::All;
            else if (c == "l" || c == "1") scope = ChannelTarget::Left;
            else if (c == "r" || c == "2") scope = ChannelTarget::Right;
            else { scope.reset(); keep(line, "channel set '" + params + "' is not supported; its filters are kept, not applied"); }
        } else if (cmd.rfind("filter", 0) == 0) {
            if (!scope) { keep(line, "filter for an unsupported channel set"); continue; }
            std::string why;
            auto band = parse_filter(params, why);
            if (!band) { keep(line, why); continue; }
            if (prof.bands.size() >= EqProfile::kMaxBands) { keep(line, "more than 32 filters"); continue; }
            band->channel = *scope;
            prof.bands.push_back(std::move(*band));
        } else {
            keep(line, "'" + std::string(trim(line.substr(0, colon))) + "' is not supported");
        }
    }
    return r;
}

std::string export_equalizer_apo(const EqProfile& prof) {
    std::string out;
    for (const auto& c : prof.comments) out += c.empty() ? "#\n" : "# " + c + "\n";
    for (const auto& u : prof.unsupported) out += "# [unsupported] " + u + "\n";
    out += "Preamp: " + fmt(prof.preamp_db) + " dB\n";

    ChannelTarget current = ChannelTarget::All;
    int n = 0;
    // All-channel bands first, then left, then right, so each Channel line appears once.
    for (const auto group : {ChannelTarget::All, ChannelTarget::Left, ChannelTarget::Right}) {
        for (const auto& b : prof.bands) {
            if (b.channel != group) continue;
            if (b.channel != current) {
                out += "Channel: " + channel_name(b.channel) + "\n";
                current = b.channel;
            }
            std::string line = "Filter " + std::to_string(++n) + ": " + (b.enabled ? "ON " : "OFF ") + b.type_token;
            if (b.width_kind == WidthKind::ShelfSlopeDb) line += " " + fmt(b.width) + " dB";
            line += " Fc " + fmt(b.freq_hz) + " Hz";
            if (has_gain(b.type)) line += " Gain " + fmt(b.gain_db) + " dB";
            if (b.width_kind == WidthKind::Q) line += " Q " + fmt(b.width);
            if (b.width_kind == WidthKind::BandwidthOct) line += " BW Oct " + fmt(b.width);
            out += line + "\n";
        }
    }
    if (current != ChannelTarget::All) out += "Channel: all\n";
    return out;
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
        double S = 0.9; // Equalizer APO default ("found by experimentation with REW")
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
