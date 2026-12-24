// The relay's copy of the order book and the accounts, built only from the chip's events. The chip
// decides everything. This copy exists to show it to visitors, like a market data feed does.
#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <vector>

#include "exchange/exchange.hpp"

namespace exchange {

// Needs every event since a Reset or since the chip started, in order. About 100 KB.
class Mirror {
public:
    struct Order {
        OrderId id{};  // 0 when the slot is empty
        AccountId account{};
        Side side{};
        Price price{};
        Quantity remaining{};
    };

    // In the middle of a command the book can look crossed. Read it only after a command's last
    // event.
    void apply(const Event& event);

    const Account& account(AccountId id) const { return accounts_[id]; }
    const std::vector<OrderId>& orders_of(AccountId id) const { return open_[id]; }
    const Order& order(OrderId id) const { return orders_[id % kMaxOrders]; }
    std::uint32_t level(Side side, Price price) const { return book(side)[price]; }
    Price best(Side side) const;  // 0 when that side is empty
    Price last_price() const { return last_price_; }  // 0 before the first trade

private:
    using Levels = std::array<std::uint32_t, kMaxPrice + 1>;

    void accept(const Event& event);
    void fill(OrderId id, Price trade_price, Quantity quantity);
    void reduce(Order& order, Quantity quantity);

    Levels& book(Side side) { return levels_[static_cast<std::size_t>(side)]; }
    const Levels& book(Side side) const { return levels_[static_cast<std::size_t>(side)]; }

    std::array<Levels, 2> levels_{};
    std::array<Order, kMaxOrders> orders_{};  // by pool slot, the low 12 bits of an order ID
    std::array<Account, kMaxAccounts> accounts_{};
    std::array<std::vector<OrderId>, kMaxAccounts> open_{};  // oldest first, at most 32 each
    Price last_price_{};
};

}  // namespace exchange
