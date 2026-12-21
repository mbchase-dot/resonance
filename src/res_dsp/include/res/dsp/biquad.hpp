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

class Biquad {
public:
    void set(const BiquadCoeffs& c) noexcept { c_ = c; }
    void reset() noexcept { z1_ = z2_ = 0.0; }

    double process(double x) noexcept {
        const double y = c_.b0 * x + z1_;
        z1_ = c_.b1 * x - c_.a1 * y + z2_;
        z2_ = c_.b2 * x - c_.a2 * y;
        return y;
    }

private:
    BiquadCoeffs c_;
    double z1_ = 0.0, z2_ = 0.0;
};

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

// Designs the sections for one EQ band. Frequency is clamped to (0, 0.49 * fs).
SectionSet design(const FilterSpec& spec, double sample_rate) noexcept;

// Magnitude in dB of a band at frequency f (for the UI graph and tests).
double magnitude_db(const SectionSet& s, double freq_hz, double sample_rate) noexcept;

} // namespace res::dsp
