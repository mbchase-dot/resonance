#pragma once
// A ring that one thread writes for ever and any other thread may read. The writer never waits:
// it overwrites the oldest frames, and a reader finds out afterwards whether that hit the frames
// it was copying. GraphHost keeps the recent input and the recent parameter changes in one.
//
// Frames are numbered from 0 and never wrap (64 bits). Each frame has `lanes` values.
//
// Why there is no data race. Every value is a lock-free atomic, so reading while it is being
// overwritten is defined and gives the old or the new one. Overwriting is detected like this: the
// writer first raises claimed_, then stores the values with release order. A reader that loads
// one of those values (acquire) therefore also sees that claimed_, and intact(), called after the
// loads, says no. On x86 all of this compiles to plain moves. (Fences would allow relaxed loads
// and stores, but ThreadSanitizer does not understand them.)

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>

namespace res::dsp {

template <typename T>
class HistoryRing {
    static_assert(std::atomic<T>::is_always_lock_free && std::atomic<std::uint64_t>::is_always_lock_free);

public:
    // Before any thread uses the ring. With a capacity of 0 it only counts frames.
    void allocate(std::uint32_t lanes, std::uint32_t capacity) {
        lanes_ = lanes;
        capacity_ = capacity;
        data_ = std::make_unique<std::atomic<T>[]>(static_cast<std::size_t>(lanes) * capacity);
    }
    std::uint32_t capacity() const noexcept { return capacity_; } // frames
    std::size_t bytes() const noexcept { return sizeof(std::atomic<T>) * lanes_ * capacity_; }

    // Writer. value(lane, i) is asked for each of the new frames, i = 0 .. frames - 1. No more
    // frames at once than the capacity (unless that is 0).
    template <typename Value>
    void write(std::uint32_t frames, Value value) noexcept {
        const std::uint64_t head = head_.load(std::memory_order_relaxed), end = head + frames;
        if (capacity_ > 0) {
            claimed_.store(end, std::memory_order_relaxed);
            const auto first = static_cast<std::uint32_t>(head % capacity_);
            for (std::uint32_t l = 0; l < lanes_; ++l) {
                std::atomic<T>* line = lane(l);
                std::uint32_t p = first;
                for (std::uint32_t i = 0; i < frames; ++i) {
                    line[p].store(value(l, i), std::memory_order_release);
                    if (++p == capacity_) p = 0;
                }
            }
        }
        head_.store(end, std::memory_order_release);
    }

    // Any thread. Number of frames written so far; frames below it can be read.
    std::uint64_t head() const noexcept { return head_.load(std::memory_order_acquire); }

    // Any thread. Copies frames from .. from + frames - 1 of one lane. What arrives is only good
    // if intact(from) is still true after the last read().
    template <typename Out>
    void read(std::uint32_t l, std::uint64_t from, std::uint32_t frames, Out* out) const noexcept {
        const std::atomic<T>* line = lane(l);
        auto p = static_cast<std::uint32_t>(from % capacity_);
        for (std::uint32_t i = 0; i < frames; ++i) {
            out[i] = static_cast<Out>(line[p].load(std::memory_order_acquire));
            if (++p == capacity_) p = 0;
        }
    }
    bool intact(std::uint64_t from) const noexcept {
        return claimed_.load(std::memory_order_relaxed) <= from + capacity_;
    }

private:
    std::atomic<T>* lane(std::uint32_t l) const noexcept { return data_.get() + static_cast<std::size_t>(l) * capacity_; }

    std::uint32_t lanes_ = 0, capacity_ = 0;
    std::unique_ptr<std::atomic<T>[]> data_;
    std::atomic<std::uint64_t> claimed_{0}; // frames below claimed_ - capacity_ are gone or going
    std::atomic<std::uint64_t> head_{0};
};

} // namespace res::dsp
