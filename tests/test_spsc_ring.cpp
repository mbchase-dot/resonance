#include <doctest/doctest.h>

#include <cstdint>
#include <thread>

#include "res/dsp/spsc_ring.hpp"
#include "res/ipc/shm_layout.hpp"

using res::dsp::SpscRing;

TEST_CASE("SpscRing push/pop order and full/empty") {
    SpscRing<int, 4> r;
    int v = 0;
    CHECK_FALSE(r.pop(v));
    for (int i = 0; i < 4; ++i) CHECK(r.push(i));
    CHECK_FALSE(r.push(99)); // full
    for (int i = 0; i < 4; ++i) {
        REQUIRE(r.pop(v));
        CHECK(v == i);
    }
    CHECK_FALSE(r.pop(v));
}

TEST_CASE("SpscRing survives index wraparound") {
    SpscRing<std::uint32_t, 8> r;
    std::uint32_t v = 0;
    for (std::uint32_t i = 0; i < 100000; ++i) {
        REQUIRE(r.push(i));
        REQUIRE(r.pop(v));
        CHECK(v == i);
    }
}

TEST_CASE("SpscRing delivers every item across threads in order") {
    SpscRing<std::uint64_t, 1024> r;
    constexpr std::uint64_t kCount = 200000;
    std::thread producer([&] {
        for (std::uint64_t i = 0; i < kCount;) {
            if (r.push(i)) ++i;
        }
    });
    std::uint64_t expected = 0;
    std::uint64_t v = 0;
    bool in_order = true;
    while (expected < kCount) {
        if (r.pop(v)) {
            in_order = in_order && (v == expected);
            ++expected;
        }
    }
    producer.join();
    CHECK(in_order);
}

TEST_CASE("Shared memory layout is trivially copyable where it must be") {
    static_assert(std::is_trivially_copyable_v<res::ipc::ParamMessage>);
    static_assert(std::is_standard_layout_v<res::ipc::Header>);
    CHECK(sizeof(res::ipc::SharedSection) > 0);
}
