#include "res/dsp/parametric_eq.hpp"

#include <algorithm>
#include <cmath>
#include <initializer_list>

#include "res/dsp/sample_guard.hpp"

namespace res::dsp {

namespace {
constexpr double kRampMs = 20.0;
constexpr double kFadeMs = 10.0;
constexpr std::array<ParamInfo, 1> kGlobalParams{{
    {ParametricEq::kChannelMode, "Channel mode", "", 0, 2, 0, 0},
}};

// A band back at 0 dB stops running once its filter has rung out to this level (-180 dBFS).
constexpr double kRungOut = 1e-9;
// Filter memory below this (-600 dBFS) is cleared, so silence never decays into denormals.
constexpr double kInaudible = 1e-30;

bool has_gain(FilterType t) noexcept {
    return t == FilterType::Peak || t == FilterType::LowShelf || t == FilterType::HighShelf;
}
bool has_slope(FilterType t) noexcept { return t == FilterType::LowPass || t == FilterType::HighPass; }

// Nearest whole number in [0, last]. v is finite.
int to_index(double v, int last) noexcept { return static_cast<int>(std::lround(std::clamp(v, 0.0, double(last)))); }

// S-shaped fade: a straight line has a kink at each end that is faintly audible as a tick.
double fade_curve(double mix) noexcept { return mix * mix * (3.0 - 2.0 * mix); }

double level(const BiquadState& s) noexcept { return std::abs(s.z1) + std::abs(s.z2); }

BiquadState flushed(const BiquadState& s) noexcept { return level(s) < kInaudible ? BiquadState{} : s; }

// Runs one section over one or two signals. coeffs_at(i) gives the coefficients for frame i.
// Two at once is nearly free: each feedback loop spends most of its time waiting on itself.
template <typename CoeffsAt>
void filter(double* x, BiquadState& state, std::uint32_t frames, CoeffsAt coeffs_at) noexcept {
    BiquadState s = state;
    for (std::uint32_t i = 0; i < frames; ++i) x[i] = s.process(x[i], coeffs_at(i));
    state = flushed(s);
}
template <typename CoeffsAt>
void filter_pair(double* x0, double* x1, BiquadState& state0, BiquadState& state1, std::uint32_t frames,
                 CoeffsAt coeffs_at) noexcept {
    BiquadState s0 = state0, s1 = state1;
    for (std::uint32_t i = 0; i < frames; ++i) {
        const BiquadCoeffs& c = coeffs_at(i);
        x0[i] = s0.process(x0[i], c);
        x1[i] = s1.process(x1[i], c);
    }
    state0 = flushed(s0);
    state1 = flushed(s1);
}
} // namespace

bool ParametricEq::prepare(const StreamSpec& spec, Arena&) {
    if (spec.channels > kMaxChannels) return false;
    spec_ = spec;
    for (auto& b : bands_) {
        b.freq.prepare(spec.sample_rate, kRampMs);
        b.gain.prepare(spec.sample_rate, kRampMs);
        b.q.prepare(spec.sample_rate, kRampMs);
        b.mix.prepare(spec.sample_rate, kFadeMs);
        switch_over(b);
        b.mix.snap(1.0); // nothing has played yet, so no fade-in
    }
    return true;
}

double ParametricEq::design_freq(double freq_hz) const noexcept {
    return std::clamp(freq_hz, 1.0, kMaxDesignFreq * spec_.sample_rate);
}

ParametricEq::Route ParametricEq::route(const Band& b) const noexcept {
    if (mode_ == ChannelMode::Linked || b.where_target == BandTarget::Both || spec_.channels < 2) return Route::All;
    const bool first = b.where_target == BandTarget::First;
    if (mode_ == ChannelMode::PerChannel) return first ? Route::Left : Route::Right;
    return first ? Route::Mid : Route::Side;
}

// Starts, continues or cancels a fade after a discrete target may have changed.
void ParametricEq::update_discrete(Band& b) noexcept {
    if (!has_slope(b.target.type) && b.target.type == b.live.type) b.live.slope_db = b.target.slope_db; // inaudible
    const bool same = b.live.type == b.target.type && b.live.slope_db == b.target.slope_db &&
                      b.live.enabled == b.enabled_target && b.live.route == route(b);
    if (same) {
        if (b.pending_switch) { // changed back before the fade-out finished
            b.pending_switch = false;
            b.mix.set_target(1.0);
        }
    } else if (!b.running) {
        switch_over(b);
    } else if (!b.pending_switch) {
        b.pending_switch = true;
        b.mix.set_target(0.0);
    }
}

// Applies every target at once while the band is inaudible, and fades it in if it does anything.
void ParametricEq::switch_over(Band& b) noexcept {
    b.live = {b.target.type, b.target.slope_db, b.enabled_target, route(b)};
    b.pending_switch = false;
    settle(b);
    b.running = b.live.enabled && !(has_gain(b.live.type) && b.target.gain_db == 0.0);
    b.mix.snap(b.running ? 0.0 : 1.0); // a wire is fully in: it can start moving without a fade
    if (b.running) b.mix.set_target(1.0);
}

// Jumps to the continuous targets and clears the filter memory.
void ParametricEq::settle(Band& b) noexcept {
    b.freq.snap(design_freq(b.target.freq_hz));
    b.gain.snap(b.target.gain_db);
    b.q.snap(b.target.q);
    b.coeffs = design({b.live.type, b.freq.current(), b.gain.current(), b.q.current(), b.live.slope_db}, spec_.sample_rate);
    for (auto& ch : b.state) ch.fill({});
}

void ParametricEq::set_param(ParamId id, double v) noexcept {
    if (!std::isfinite(v)) return; // keep the last good value
    if (id == kChannelMode) {
        const auto mode = static_cast<ChannelMode>(to_index(v, 2));
        if (mode == mode_) return;
        mode_ = mode;
        for (auto& b : bands_) update_discrete(b);
        return;
    }
    const auto band = id / kBandStride;
    if (band >= kMaxBands) return;
    Band& b = bands_[band];

    // Ramps a continuous field, or just stores it while the band is a wire.
    const auto move = [&](double& target, LinearSmoother& smoother, double value, double smoothed) {
        if (value == target) return; // don't restart a ramp that is already on its way there
        target = value;
        if (b.running) smoother.set_target(smoothed);
        else smoother.snap(smoothed);
    };
    switch (id % kBandStride) {
    case kFreq: {
        const double f = std::clamp(v, kMinFreqHz, kMaxFreqHz);
        move(b.target.freq_hz, b.freq, f, design_freq(f));
        break;
    }
    case kQ: {
        const double q = std::clamp(v, kMinQ, kMaxQ);
        move(b.target.q, b.q, q, q);
        break;
    }
    case kGain: {
        const double g = std::clamp(v, -kMaxGainDb, kMaxGainDb);
        // An enabled band resting at 0 dB starts running from there.
        if (g != b.target.gain_db && b.live.enabled && has_gain(b.live.type)) b.running = true;
        move(b.target.gain_db, b.gain, g, g);
        break;
    }
    case kType: b.target.type = static_cast<FilterType>(to_index(v, 7)); update_discrete(b); break;
    case kSlope: b.target.slope_db = 6 * (1 + to_index(v / 6.0 - 1.0, 7)); update_discrete(b); break;
    case kEnabled: b.enabled_target = v >= 0.5; update_discrete(b); break;
    case kTarget: b.where_target = static_cast<BandTarget>(to_index(v, 2)); update_discrete(b); break;
    default: break;
    }
}

// Fills ramp_ with one filter per frame along the current ramps, and moves the smoothers on.
void ParametricEq::design_ramp(Band& b, std::uint32_t frames) noexcept {
    std::uint32_t done = 0;
    while (done < frames) {
        // The next stretch in which all three move in a straight line.
        std::uint32_t n = frames - done;
        for (const auto* s : {&b.freq, &b.gain, &b.q})
            if (s->ramping()) n = std::min(n, s->remaining());
        DesignRamp ramp({b.live.type, b.freq.current(), b.gain.current(), b.q.current(), b.live.slope_db},
                        b.freq.step(), b.gain.step(), b.q.step(), spec_.sample_rate);
        for (std::uint32_t i = done; i < done + n; ++i) ramp.next(ramp_[i].data());
        for (auto* s : {&b.freq, &b.gain, &b.q}) s->advance(n);
        done += n;
    }
    b.coeffs = design({b.live.type, b.freq.current(), b.gain.current(), b.q.current(), b.live.slope_db}, spec_.sample_rate);
}

void ParametricEq::process_chunk(Band& b, double* const* channels, std::uint32_t chans, std::uint32_t frames) noexcept {
    const bool ramping = b.freq.ramping() || b.gain.ramping() || b.q.ramping();
    if (ramping) design_ramp(b, frames);

    const bool fading = b.mix.ramping();
    double mix[kChunk];
    if (fading)
        for (std::uint32_t i = 0; i < frames; ++i) mix[i] = fade_curve(b.mix.next());

    // Filters `count` signals in place, using filter memory first_state onwards.
    const auto run = [&](double* const* x, std::uint32_t first_state, std::uint32_t count) {
        const auto each = [&](std::size_t section, auto coeffs_at) {
            std::uint32_t k = 0;
            for (; k + 1 < count; k += 2)
                filter_pair(x[k], x[k + 1], b.state[first_state + k][section], b.state[first_state + k + 1][section],
                            frames, coeffs_at);
            if (k < count) filter(x[k], b.state[first_state + k][section], frames, coeffs_at);
        };
        for (std::size_t s = 0; s < static_cast<std::size_t>(b.coeffs.count); ++s) {
            if (ramping) each(s, [&](std::uint32_t i) -> const BiquadCoeffs& { return ramp_[i][s]; });
            else each(s, [c = b.coeffs.sections[s]](std::uint32_t) -> const BiquadCoeffs& { return c; });
        }
    };

    // One signal at a time, for the cases that need the band's input as well as its output.
    double in[kChunk], out[kChunk];
    const auto run_channels = [&](std::uint32_t first, std::uint32_t count) {
        if (!fading) {
            run(channels + first, first, count);
            return;
        }
        for (std::uint32_t c = first; c < first + count; ++c) {
            double* x = channels[c];
            std::copy_n(x, frames, in);
            run(&x, c, 1);
            for (std::uint32_t i = 0; i < frames; ++i) x[i] = in[i] + mix[i] * (x[i] - in[i]);
        }
    };

    switch (b.live.route) {
    case Route::All: run_channels(0, chans); break;
    case Route::Left: run_channels(0, 1); break;
    case Route::Right:
        if (chans > 1) run_channels(1, 1);
        break;
    case Route::Mid:
    case Route::Side: {
        if (chans < 2) break;
        // L = M + S and R = M - S: a change to M goes to both, a change to S with opposite signs.
        const double sign = b.live.route == Route::Mid ? 1.0 : -1.0;
        double* l = channels[0];
        double* r = channels[1];
        for (std::uint32_t i = 0; i < frames; ++i) in[i] = out[i] = 0.5 * (l[i] + sign * r[i]);
        double* x = out;
        run(&x, 0, 1);
        for (std::uint32_t i = 0; i < frames; ++i) {
            const double change = (out[i] - in[i]) * (fading ? mix[i] : 1.0);
            l[i] += change;
            r[i] += sign * change;
        }
        break;
    }
    }
}

void ParametricEq::process(Block& block) noexcept {
    const std::uint32_t frames = block.frames();
    const std::uint32_t chans = std::min(block.channel_count(), spec_.channels);

    if (std::none_of(bands_.begin(), bands_.end(), [](const Band& b) { return b.running; }))
        return; // bit-identical when the EQ has nothing to do

    for (std::uint32_t c = 0; c < chans; ++c)
        for (double& x : block.channel(c)) x = clean_sample(x);

    for (auto& b : bands_) {
        for (std::uint32_t start = 0; start < frames && b.running;) {
            std::uint32_t n = std::min(kChunk, frames - start);
            if (b.mix.ramping()) n = std::min(n, b.mix.remaining()); // switch on the exact frame
            double* x[kMaxChannels];
            for (std::uint32_t c = 0; c < chans; ++c) x[c] = block.channel(c).data() + start;
            process_chunk(b, x, chans, n);
            start += n;

            if (b.pending_switch && !b.mix.ramping()) {
                switch_over(b);
            } else if (has_gain(b.live.type) && b.target.gain_db == 0.0 && !b.gain.ramping()) {
                double ring = 0.0;
                for (std::uint32_t c = 0; c < chans; ++c) ring = std::max(ring, level(b.state[c][0]));
                if (ring < kRungOut) switch_over(b); // a wire again: stop running
            }
        }
    }
}

void ParametricEq::reset() noexcept {
    for (auto& b : bands_)
        for (auto& ch : b.state) ch.fill({});
}

bool ParametricEq::applies_to(const Band& b, int channel) const noexcept {
    switch (route(b)) {
    case Route::All: return true;
    case Route::Left:
    case Route::Mid: return channel == 0;
    default: return channel == 1;
    }
}

double ParametricEq::response_db(double freq_hz, int channel) const noexcept {
    double total = 0.0;
    for (const auto& b : bands_)
        if (b.enabled_target && applies_to(b, channel))
            total += magnitude_db(design(b.target, spec_.sample_rate), freq_hz, spec_.sample_rate);
    return total;
}

std::vector<FilterSpec> ParametricEq::filters(int channel) const {
    std::vector<FilterSpec> out;
    for (const auto& b : bands_)
        if (b.enabled_target && applies_to(b, channel)) out.push_back(b.target);
    return out;
}

EffectInfo ParametricEq::info() const {
    return {"core.parametric_eq", "Parametric EQ", kGlobalParams, {}, kChannelMode, 0};
}

} // namespace res::dsp
