#include "bots.hpp"

#include <algorithm>
#include <vector>

namespace exchange {
namespace {

constexpr Price kFairPrice = 100;
constexpr int kLevels = 5;  // quotes per side
constexpr Quantity kQuoteSize = 10;
constexpr int kSharesPerStep = 10;  // each 10 shares sold move the quotes up by 1

}  // namespace

// Quotes around a price that depends only on how many shares it holds. Buying from it makes the
// next share dearer, so its stock pulls the price back and it needs no memory.
void Bots::quote(const Mirror& mirror, const Send& send) {
    const Account& account = mirror.account(kMarketMaker);
    const int shares = account.shares + account.shares_reserved;
    const int center = std::clamp(kFairPrice + (kStartingShares - shares) / kSharesPerStep,
                                  kMinPrice + kLevels, kMaxPrice - kLevels);

    // Few shares left are spread over all prices, so there is always something for sale at each.
    const int size[2] = {kQuoteSize, std::clamp(shares / kLevels, 1, int{kQuoteSize})};

    bool wanted[2][kMaxPrice + 1]{};
    for (int step = 1; step <= kLevels; ++step) {
        wanted[static_cast<int>(Side::Buy)][center - step] = true;
        wanted[static_cast<int>(Side::Sell)][center + step] = step <= shares;
    }
    // Keep full quotes that are still right, so a quiet market causes no messages.
    for (const OrderId id : mirror.orders_of(kMarketMaker)) {
        const Mirror::Order& order = mirror.order(id);
        bool& slot = wanted[static_cast<int>(order.side)][order.price];
        if (slot && order.remaining == size[static_cast<int>(order.side)]) {
            slot = false;
        } else {
            send({.type = CommandType::Cancel, .account = kMarketMaker, .order = id});
        }
    }
    for (int step = 1; step <= kLevels; ++step) {
        for (const Side side : {Side::Buy, Side::Sell}) {
            const int price = side == Side::Buy ? center - step : center + step;
            if (!wanted[static_cast<int>(side)][price]) continue;
            send({.type = CommandType::NewOrder,
                  .side = side,
                  .order_type = OrderType::Limit,
                  .account = kMarketMaker,
                  .price = static_cast<Price>(price),
                  .quantity = static_cast<Quantity>(size[static_cast<int>(side)])});
        }
    }
}

void Bots::tick(const Mirror& mirror, const Send& send) {
    if (mirror.account(kMarketMaker).open) quote(mirror, send);
    for (AccountId id = kFirstTrader; id < kBotAccounts; ++id) {
        if (!mirror.account(id).open || random_() % 3 != 0) continue;
        send({.type = CommandType::NewOrder,
              .side = random_() % 2 == 0 ? Side::Buy : Side::Sell,
              .order_type = OrderType::Market,
              .account = id,
              .quantity = static_cast<Quantity>(1 + random_() % 8)});
    }
}

}  // namespace exchange
