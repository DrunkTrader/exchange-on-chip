// A histogram of durations with a fixed size and a bounded error. Used for latency on the chip.
#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>

namespace exchange {

// Values below 32 have a bucket each. Above that, every power of two is split into 16 equal
// buckets, so a bucket is at most 1/16 as wide as its smallest value. Integers only, 1,864 bytes.
class Histogram {
public:
    // Constant time. The count is 32-bit, so it holds up to 4,294,967,295 samples.
    void add(std::uint32_t value) {
        ++buckets_[bucket_of(value)];
        ++count_;
        max_ = std::max(max_, value);
    }

    std::uint32_t count() const { return count_; }
    std::uint32_t max() const { return max_; }  // exact, 0 when empty

    // The value that per_mille of 1000 samples do not exceed: 500 is the median, 999 is p99.9.
    // Takes 1 to 1000. Never below the true value and at most 1/16 above it. 0 when empty.
    std::uint32_t percentile(std::uint32_t per_mille) const {
        const std::uint64_t rank = (std::uint64_t{count_} * per_mille + 999) / 1000;
        std::uint64_t seen = 0;
        for (std::size_t bucket = 0; bucket < buckets_.size(); ++bucket) {
            seen += buckets_[bucket];
            if (seen >= rank) return std::min(largest_in(bucket), max_);
        }
        return max_;
    }

private:
    // The top five bits of the value pick the bucket. shift is how many bits are dropped.
    static std::size_t bucket_of(std::uint32_t value) {
        if (value < 32) return value;
        const int shift = std::bit_width(value) - 5;
        return static_cast<std::size_t>(shift) * 16 + (value >> shift);
    }

    static std::uint32_t largest_in(std::size_t bucket) {
        if (bucket < 32) return static_cast<std::uint32_t>(bucket);
        const std::size_t shift = bucket / 16 - 1;
        const auto top_bits = static_cast<std::uint32_t>(bucket % 16 + 16);
        return ((top_bits + 1) << shift) - 1;  // the last bucket wraps to the largest uint32_t
    }

    std::array<std::uint32_t, 464> buckets_{};  // bucket_of(0xFFFFFFFF) is 463
    std::uint32_t count_{};
    std::uint32_t max_{};
};

}  // namespace exchange
