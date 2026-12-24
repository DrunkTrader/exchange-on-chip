// Repeatable random commands and a hash of the events they cause. The PC tests use both now.
// The chip will run the same commands and must reach the same hash. Both must start from a newly
// constructed Exchange. After a Reset the order IDs differ, and so does the hash.
#pragma once

#include <array>
#include <cstdint>
#include <span>

#include "exchange/exchange.hpp"

namespace exchange {

inline constexpr std::uint64_t kDefaultSeed = 1;

// 64-bit FNV-1a over each event field, low byte first. Struct padding is never hashed.
class EventHash {
public:
    void add(std::span<const Event> events);  // the order of events matters
    std::uint64_t value() const { return hash_; }

private:
    // Takes the low `count` bytes of value.
    void add_bytes(std::uint32_t value, int count);

    std::uint64_t hash_{0xcbf29ce484222325};
};

// Makes repeatable random commands. Each cycle resets the exchange, opens accounts, fills the
// order pool, then trades. Pass every result to observe(), so it can cancel orders that exist.
// About 4 KB, so give it static storage on the chip.
class CommandGenerator {
public:
    explicit CommandGenerator(std::uint64_t seed) : state_{seed} {}

    Command next();                               // the next command in the sequence
    void observe(std::span<const Event> events);  // the engine's answer to that command

private:
    // Kept for cancels. 512 entries are 4 KB, small enough for the chip.
    struct RecentOrder {
        OrderId order{};
        AccountId account{};
    };

    std::uint32_t random();
    std::uint32_t below(std::uint32_t limit);
    bool one_in(std::uint32_t n) { return below(n) == 0; }

    Price pick_band();
    AccountId pick_account();
    Command resting_order();
    Command trading_command();
    Command any_order();
    Command any_cancel();

    std::uint64_t state_;
    std::uint32_t step_{};
    std::uint32_t cycle_{};
    std::uint32_t recent_count_{};
    Price band_{};
    std::array<RecentOrder, 512> recent_{};
};

}  // namespace exchange
