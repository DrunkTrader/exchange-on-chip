// Three accounts that trade by themselves, so visitors always find a market.
#pragma once

#include <cstdint>
#include <functional>
#include <random>

#include "mirror.hpp"

namespace exchange {

inline constexpr AccountId kMarketMaker = 0;
inline constexpr AccountId kFirstTrader = 1;
inline constexpr AccountId kBotAccounts = 3;  // accounts 0 to 2, never given to a visitor

class Bots {
public:
    using Send = std::function<bool(const Command&)>;

    // Call once a second, between commands. send may refuse, the next call tries again.
    void tick(const Mirror& mirror, const Send& send);

private:
    static void quote(const Mirror& mirror, const Send& send);

    std::minstd_rand random_{std::random_device{}()};
};

}  // namespace exchange
