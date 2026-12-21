// FIX-FX-2: the ring that keeps recent input for graph swaps. One writer that never waits, readers
// that notice being overtaken.
#include <doctest/doctest.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <thread>
#include <vector>

#include "res/dsp/history_ring.hpp"

using res::dsp::HistoryRing;

TEST_CASE("HistoryRing keeps the newest frames of every lane and knows which are gone") {
    HistoryRing<float> ring;
    ring.allocate(2, 10);
    CHECK(ring.bytes() == 80);
    std::uint64_t t = 0;
    auto write = [&](std::uint32_t frames) {
        ring.write(frames, [&](std::uint32_t lane, std::uint32_t i) { return static_cast<float>((t + i) * 10 + lane); });
        t += frames;
    };
    write(7);
    CHECK(ring.head() == 7);
    CHECK(ring.intact(0));
    write(3);
    CHECK(ring.intact(0));
    write(4); // wraps: frames 0 to 3 are gone
    CHECK(ring.head() == 14);
    CHECK_FALSE(ring.intact(3));
    CHECK(ring.intact(4));
    std::array<double, 10> x{};
    for (std::uint32_t lane = 0; lane < 2; ++lane) {
        ring.read(lane, 4, 10, x.data());
        for (std::uint32_t i = 0; i < 10; ++i) CHECK(x[i] == (4 + i) * 10 + lane);
    }

    HistoryRing<float> none; // only counts
    none.allocate(2, 0);
    none.write(5, [](std::uint32_t, std::uint32_t) { return 1.0f; });
    CHECK(none.head() == 5);
    CHECK(none.bytes() == 0);
}

TEST_CASE("HistoryRing: a reader never takes overwritten frames for good ones") {
    // Every value follows from its frame number, so a frame from another lap can't pass for a good
    // one. The writer runs as fast as it can, so the reader is overtaken all the time.
    constexpr std::uint32_t kCapacity = 4096, kBlock = 64;
    HistoryRing<std::uint64_t> ring;
    ring.allocate(2, kCapacity);
    std::atomic<bool> stop{false};
    std::thread writer([&] {
        std::uint64_t t = 0;
        while (!stop.load(std::memory_order_relaxed)) {
            ring.write(kBlock, [&](std::uint32_t lane, std::uint32_t i) { return (t + i) * 2 + lane; });
            t += kBlock;
        }
    });
    std::uint64_t good = 0, overtaken = 0, wrong = 0;
    std::vector<std::uint64_t> a(kCapacity), b(kCapacity);
    // Reads from the oldest frame on (overtaken nearly always) and close behind the writer.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    for (int k = 0; (good < 2000 || overtaken < 2000) && std::chrono::steady_clock::now() < deadline; ++k) {
        const std::uint64_t head = ring.head();
        if (head < kCapacity) continue;
        const std::uint32_t n = k % 2 ? kCapacity : kBlock;
        ring.read(0, head - n, n, a.data());
        ring.read(1, head - n, n, b.data());
        if (!ring.intact(head - n)) {
            ++overtaken;
            continue;
        }
        ++good;
        for (std::uint32_t i = 0; i < n; ++i) wrong += a[i] != (head - n + i) * 2 || b[i] != (head - n + i) * 2 + 1;
    }
    stop = true;
    writer.join();
    CHECK(good > 0);
    CHECK(overtaken > 0);
    CHECK(wrong == 0);
}
