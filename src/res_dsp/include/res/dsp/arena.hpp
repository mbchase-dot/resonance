#pragma once
// Bump allocator handed to Effect::prepare() on the control thread.
// All memory an effect needs at run time comes from here, so process() never allocates.

#include <cstddef>
#include <cstdint>
#include <memory>
#include <new>
#include <type_traits>

namespace res::dsp {

class Arena {
public:
    explicit Arena(std::size_t capacity_bytes)
        : storage_(new std::byte[capacity_bytes]), capacity_(capacity_bytes) {}

    Arena(const Arena&) = delete;
    Arena& operator=(const Arena&) = delete;

    // Returns nullptr when the arena is full: callers must check in prepare().
    template <typename T>
    T* allocate(std::size_t count) noexcept {
        static_assert(std::is_trivially_destructible_v<T>, "Arena memory is never destructed");
        std::size_t space = capacity_ - used_;
        void* p = storage_.get() + used_;
        if (!std::align(alignof(T), sizeof(T) * count, p, space)) {
            return nullptr;
        }
        auto* typed = static_cast<T*>(p);
        used_ = capacity_ - space + sizeof(T) * count;
        for (std::size_t i = 0; i < count; ++i) {
            new (typed + i) T{};
        }
        return typed;
    }

    std::size_t used() const noexcept { return used_; }
    std::size_t capacity() const noexcept { return capacity_; }

private:
    std::unique_ptr<std::byte[]> storage_;
    std::size_t capacity_;
    std::size_t used_ = 0;
};

} // namespace res::dsp
