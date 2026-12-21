#include "res/config/profile.hpp"

#include <algorithm>
#include <cmath>
#include <sstream>

#include <toml++/toml.hpp>

namespace res::config {

namespace {

bool is_shelf(dsp::FilterType t) { return t == dsp::FilterType::LowShelf || t == dsp::FilterType::HighShelf; }
bool has_gain(dsp::FilterType t) { return t == dsp::FilterType::Peak || is_shelf(t); }

toml::array string_array(const std::vector<std::string>& v) {
    toml::array a;
    for (const auto& s : v) a.push_back(s);
    return a;
}

const char* channel_text(ChannelTarget c) {
    switch (c) {
    case ChannelTarget::Left: return "L";
    case ChannelTarget::Right: return "R";
    case ChannelTarget::All: break;
    }
    return "all";
}

// Number that may be written as an integer (freq_hz = 100) or a float.
std::optional<double> number(const toml::node_view<const toml::node>& n) {
    if (auto d = n.value<double>()) return *d;
    return std::nullopt;
}

} // namespace

std::string profile_to_toml(const Profile& p) {
    toml::table root;
    root.insert("schema", Profile::kSchema);
    root.insert("name", p.name);
    if (p.has_device) {
        root.insert("device", toml::table{{"endpoint_id", p.device.endpoint_id}, {"friendly_name", p.device.friendly_name}});
    }

    toml::table eq;
    eq.insert("preamp_db", p.eq.preamp_db);
    eq.insert("comments", string_array(p.eq.comments));
    eq.insert("unsupported", string_array(p.eq.unsupported));
    toml::array bands;
    for (const auto& b : p.eq.bands) {
        toml::table t;
        t.insert("type", b.type_token);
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
    toml::table root;
    try {
        root = toml::parse(text);
    } catch (const toml::parse_error& e) {
        std::ostringstream os;
        os << "line " << e.source().begin.line << ": " << e.description();
        r.errors.push_back(os.str());
        return r;
    }

    auto& p = r.profile;
    const auto schema = root["schema"].value<std::int64_t>();
    if (!schema) { r.errors.push_back("missing 'schema'"); return r; }
    if (*schema > Profile::kSchema) {
        r.errors.push_back("profile was written by a newer Resonance (schema " + std::to_string(*schema) + ")");
        return r;
    }
    p.name = root["name"].value_or(std::string("Unnamed"));

    if (auto dev = root["device"].as_table()) {
        p.has_device = true;
        p.device.endpoint_id = (*dev)["endpoint_id"].value_or(std::string());
        p.device.friendly_name = (*dev)["friendly_name"].value_or(std::string());
    }

    const auto eq = root["eq"];
    p.eq.preamp_db = eq["preamp_db"].value_or(0.0);
    if (auto a = eq["comments"].as_array())
        for (const auto& n : *a) if (auto s = n.value<std::string>()) p.eq.comments.push_back(*s);
    if (auto a = eq["unsupported"].as_array())
        for (const auto& n : *a) if (auto s = n.value<std::string>()) p.eq.unsupported.push_back(*s);

    if (auto bands = eq["band"].as_array()) {
        int idx = 0;
        for (const auto& node : *bands) {
            ++idx;
            const auto* t = node.as_table();
            const std::string where = "eq.band " + std::to_string(idx);
            if (!t) { r.warnings.push_back(where + ": not a table, ignored"); continue; }
            const toml::node_view<const toml::node> v{t};
            EqBand b;
            const std::string token = v["type"].value_or(std::string());
            if (!filter_type_from_token(token, b.type, b.type_token)) {
                r.warnings.push_back(where + ": unknown type '" + token + "', ignored");
                continue;
            }
            const auto f = number(v["freq_hz"]);
            if (!f || *f <= 0) { r.warnings.push_back(where + ": missing or bad freq_hz, ignored"); continue; }
            b.freq_hz = *f;
            if (has_gain(b.type)) {
                const auto g = number(v["gain_db"]);
                if (!g) { r.warnings.push_back(where + ": missing gain_db, ignored"); continue; }
                b.gain_db = std::clamp(*g, -30.0, 30.0);
                if (b.gain_db != *g) r.warnings.push_back(where + ": gain clamped to +/-30 dB");
            }
            b.width_kind = WidthKind::Default;
            b.width = 0.0;
            if (auto q = number(v["q"])) { b.width_kind = WidthKind::Q; b.width = *q; }
            else if (auto bw = number(v["bw_oct"])) { b.width_kind = WidthKind::BandwidthOct; b.width = *bw; }
            else if (auto sl = number(v["slope_db"])) { b.width_kind = WidthKind::ShelfSlopeDb; b.width = *sl; }
            if (b.width_kind != WidthKind::Default && !(b.width > 0)) {
                r.warnings.push_back(where + ": width must be positive, ignored");
                continue;
            }
            if (b.width_kind == WidthKind::Default &&
                (b.type == dsp::FilterType::Peak || b.type == dsp::FilterType::AllPass)) {
                r.warnings.push_back(where + ": needs q or bw_oct, ignored");
                continue;
            }
            b.enabled = v["enabled"].value_or(true);
            const std::string ch = v["channel"].value_or(std::string("all"));
            if (ch == "L" || ch == "l") b.channel = ChannelTarget::Left;
            else if (ch == "R" || ch == "r") b.channel = ChannelTarget::Right;
            else if (ch != "all") r.warnings.push_back(where + ": unknown channel '" + ch + "', using all");
            const bool default_corner = is_shelf(b.type) && b.width_kind != WidthKind::Default && b.type_token.back() != 'C';
            b.corner_freq = is_shelf(b.type) && v["corner"].value_or(default_corner);
            if (p.eq.bands.size() >= EqProfile::kMaxBands) {
                r.warnings.push_back(where + ": more than 32 bands, ignored");
                continue;
            }
            p.eq.bands.push_back(std::move(b));
        }
    }

    const auto lim = root["limiter"];
    p.limiter.enabled = lim["enabled"].value_or(true);
    p.limiter.ceiling_db = std::clamp(lim["ceiling_db"].value_or(-1.0), -12.0, 0.0);
    p.limiter.release_ms = std::clamp(lim["release_ms"].value_or(100.0), 10.0, 1000.0);
    r.ok = true;
    return r;
}

} // namespace res::config
