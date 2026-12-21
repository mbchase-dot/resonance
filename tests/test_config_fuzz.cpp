// FIX-UI: feeds mutated profile files to both importers. Deterministic: the same files on
// every run. For a long run build with sanitizers and more iterations, e.g.
//   cmake -B build/asan -DCMAKE_CXX_FLAGS="-fsanitize=address,undefined,float-cast-overflow
//     -fno-sanitize-recover=all -DRES_FUZZ_ITERATIONS=1000000"
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <iterator>
#include <ostream>
#include <random>
#include <string>
#include <string_view>
#include <vector>

#include <doctest/doctest.h>

#include "eq_fixtures.hpp"
#include "res/config/limits.hpp"
#include "res/config/profile.hpp"

#ifndef RES_FUZZ_ITERATIONS
#define RES_FUZZ_ITERATIONS 1500 // of each importer; about two seconds in a debug build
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
            if (gentle) replace_value(s);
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

    void mutate(std::string& s) {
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

} // namespace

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
