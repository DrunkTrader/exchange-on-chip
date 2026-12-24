// A rate limit that allows short bursts.
#pragma once

#include <algorithm>
#include <chrono>

namespace exchange {

// Holds up to `burst` tokens and gains `rate` of them each second. One action costs one token.
class TokenBucket {
public:
    using Clock = std::chrono::steady_clock;

    TokenBucket(double rate, double burst) : rate_{rate}, burst_{burst}, tokens_{burst} {}

    bool take(Clock::time_point now) {
        refill(now);
        if (tokens_ < 1) return false;
        tokens_ -= 1;
        return true;
    }
    bool full(Clock::time_point now) {
        refill(now);
        return tokens_ >= burst_;
    }

private:
    void refill(Clock::time_point now) {
        const std::chrono::duration<double> passed = now - last_;
        tokens_ = std::min(burst_, tokens_ + passed.count() * rate_);
        last_ = now;
    }

    double rate_;
    double burst_;
    double tokens_;
    Clock::time_point last_{Clock::now()};
};

}  // namespace exchange
