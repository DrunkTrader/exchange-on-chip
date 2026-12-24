// A fixed queue between exactly two threads: one only adds, the other only removes. No locks.
#pragma once

#include <array>
#include <atomic>
#include <cstdint>

namespace exchange {

// Entries are named by their place in the stream since the start, not by their place in the array.
// The protocol uses these numbers as its sequence numbers. They wrap around at 2^32, which is safe
// because only differences are compared and the capacity is a power of two.
//
// How two cores share it without a lock:
//   push() writes the entry, then stores end_ with release.
//   end() loads end_ with acquire. Seeing the new value guarantees seeing the entry behind it.
//   release() and free() do the same in the other direction with begin_, so the producer only
//   overwrites entries the consumer has finished with.
// Each side is the only writer of its own number, so it may read that one relaxed.
template <class T, std::uint32_t Capacity> class SpscQueue {
    static_assert(Capacity != 0 && (Capacity & (Capacity - 1)) == 0);

public:
    static constexpr std::uint32_t kCapacity = Capacity;

    // Producer only.
    std::uint32_t free() const {
        return Capacity - (end_.load(std::memory_order_relaxed) -
                           begin_.load(std::memory_order_acquire));
    }
    void push(const T& value) {  // needs free() > 0
        const std::uint32_t end = end_.load(std::memory_order_relaxed);
        entries_[end % Capacity] = value;
        end_.store(end + 1, std::memory_order_release);
    }
    std::uint32_t next() const { return end_.load(std::memory_order_relaxed); }  // of next push()

    // Consumer only. It may read any entry in [begin, end), as often as it likes.
    std::uint32_t begin() const { return begin_.load(std::memory_order_relaxed); }
    std::uint32_t end() const { return end_.load(std::memory_order_acquire); }
    const T& operator[](std::uint32_t number) const { return entries_[number % Capacity]; }
    void release(std::uint32_t new_begin) {  // gives back everything before new_begin
        begin_.store(new_begin, std::memory_order_release);
    }

private:
    std::atomic<std::uint32_t> begin_{};
    std::atomic<std::uint32_t> end_{};
    std::array<T, Capacity> entries_{};
};

}  // namespace exchange
