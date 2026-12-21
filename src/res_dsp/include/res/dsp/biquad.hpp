#pragma once
// Biquad filters (DSP-1). Transposed direct form II in double precision.
// Designs follow the RBJ Audio EQ Cookbook; pass filters steeper than 12 dB/oct are
// Butterworth cascades (order = slope / 6).

#include <array>
#include <complex>
#include <cstdint>

namespace res::dsp {

enum class FilterType : std::uint8_t {
    Peak,
    LowShelf,
    HighShelf,
    LowPass,   // slope 6..48 dB/oct
    HighPass,  // slope 6..48 dB/oct
    Notch,
    BandPass,  // constant 0 dB peak gain
    AllPass,
};

struct BiquadCoeffs {
    double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0; // a0 normalised to 1

    // Complex response at normalised angular frequency w = 2*pi*f/fs.
    std::complex<double> response(double w) const noexcept;
};

// Filter memory on its own, so several channels can share one set of coefficients.
struct BiquadState {
    double z1 = 0.0, z2 = 0.0;

    double process(double x, const BiquadCoeffs& c) noexcept {
        const double y = c.b0 * x + z1;
        z1 = (c.b1 * x + z2) - c.a1 * y; // this order keeps the feedback path one addition shorter
        z2 = c.b2 * x - c.a2 * y;
        return y;
    }
};

class Biquad {
public:
    void set(const BiquadCoeffs& c) noexcept { c_ = c; }
    void reset() noexcept { state_ = {}; }
    double process(double x) noexcept { return state_.process(x, c_); }

private:
    BiquadCoeffs c_;
    BiquadState state_;
};

// What the EQ accepts. Values outside are held at the nearest limit.
inline constexpr double kMinFreqHz = 10.0, kMaxFreqHz = 24000.0;
inline constexpr double kMaxGainDb = 30.0; // and -kMaxGainDb
inline constexpr double kMinQ = 0.025, kMaxQ = 40.0;

// Highest resonance of a shelf. How steep a shelf can get depends on its gain (S up to 5.03 at
// 12 dB, 1.90 at 24 dB). At that slope it would ring forever, so from this Q on it gets no
// steeper. The sharpest peak band rings just as long (Q 40 at +30 dB): 60 dB down in 500 cycles.
inline constexpr double kMaxShelfQ = 225.0;

struct FilterSpec {
    FilterType type = FilterType::Peak;
    double freq_hz = 1000.0;
    double gain_db = 0.0;   // Peak and shelves only
    double q = 0.7071;      // Peak, Notch, BandPass, AllPass bandwidth; shelf slope S (0.05..50);
                            // LowPass/HighPass resonance at 12 dB/oct only (0.7071 = Butterworth)
    int slope_db = 12;      // LowPass/HighPass: 6, 12, 18, 24, 30, 36, 42 or 48
};

// Up to 4 biquad sections (48 dB/oct = 8th order = 4 sections).
inline constexpr int kMaxSections = 4;

struct SectionSet {
    std::array<BiquadCoeffs, kMaxSections> sections{};
    int count = 0;

    std::complex<double> response(double w) const noexcept;
};

// Highest frequency a filter is designed for, as a share of the sample rate.
inline constexpr double kMaxDesignFreq = 0.49;

// Designs the sections for one EQ band. Frequency is clamped to 1 Hz .. kMaxDesignFreq * fs.
SectionSet design(const FilterSpec& spec, double sample_rate) noexcept;

// Redesigns one band every sample while its frequency, gain and Q move in straight lines (a
// parameter ramp). Gives the same filters as calling design() each time, but steps sin, cos and
// 10^x with one multiplication instead of evaluating them, so it is cheap enough to run per
// sample. Rounding grows with the number of steps: start a new ramp every hundred or so.
class DesignRamp {
public:
    // `start` holds the values before the first sample; next() moves by the steps, then designs.
    // The frequency must stay between 1 Hz and kMaxDesignFreq * fs over the whole ramp.
    DesignRamp(const FilterSpec& start, double freq_step_hz, double gain_step_db, double q_step,
               double sample_rate) noexcept;

    int section_count() const noexcept { return count_; }
    // Writes section_count() sections.
    void next(BiquadCoeffs* sections) noexcept;

private:
    FilterType type_;
    int count_;
    double sin_half_, cos_half_;      // of w0 / 2
    double sin_step_, cos_step_;      // rotation of w0 / 2 per sample
    double amp_, amp_step_;           // RBJ's A = 10^(gain / 40), and its ratio per sample
    double q_, q_step_;
    std::array<double, kMaxSections> two_q_; // pass filters: 2Q per section, 0 = first order
};

// Magnitude in dB of a band at frequency f (for the UI graph and tests).
double magnitude_db(const SectionSet& s, double freq_hz, double sample_rate) noexcept;

} // namespace res::dsp
