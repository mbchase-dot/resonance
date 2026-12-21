#include <doctest/doctest.h>

#include "res/device/device.hpp"

using namespace res::device;

TEST_CASE("PCM bitrate = rate x bits x channels") {
    PcmFormat f{48000, 24, 24, 2, SampleType::Int};
    CHECK(f.bitrate_bps() == 2'304'000);
    PcmFormat cd{44100, 16, 16, 2, SampleType::Int};
    CHECK(cd.bitrate_bps() == 1'411'200);
}

TEST_CASE("Standard candidates cover every rate and depth in the brief") {
    const auto c = standard_candidates(2);
    CHECK(c.size() == 7 * 5);
    bool has_384_float = false, has_441_16 = false, has_24_in_32 = false;
    for (const auto& f : c) {
        CHECK(f.channels == 2);
        has_384_float |= f.sample_rate == 384000 && f.type == SampleType::Float;
        has_441_16 |= f.sample_rate == 44100 && f.container_bits == 16;
        has_24_in_32 |= f.container_bits == 32 && f.valid_bits == 24;
    }
    CHECK(has_384_float);
    CHECK(has_441_16);
    CHECK(has_24_in_32);
}

TEST_CASE("describe() is readable") {
    CHECK(describe({48000, 32, 24, 2, SampleType::Int}) == "48 kHz / 24-bit int (in 32) / 2 ch / 3.072 Mbps");
    CHECK(describe({44100, 16, 16, 2, SampleType::Int}) == "44.1 kHz / 16-bit int / 2 ch / 1.411 Mbps");
    CHECK(describe({96000, 32, 32, 2, SampleType::Float}) == "96 kHz / 32-bit float / 2 ch / 6.144 Mbps");
}
