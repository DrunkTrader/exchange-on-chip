#include "mirror.hpp"

namespace exchange {

void Mirror::apply(const Event& event) {
    switch (event.type) {
        case EventType::AccountOpened:
            accounts_[event.account] = {
                .cash = kStartingCash, .shares = kStartingShares, .open = true};
            break;
        case EventType::AccountClosed: accounts_[event.account] = {}; break;
        case EventType::Accepted: accept(event); break;
        case EventType::Rejected: break;
        case EventType::Trade:
            fill(event.order, event.price, event.quantity);
            fill(event.resting_order, event.price, event.quantity);
            last_price_ = event.price;
            break;
        case EventType::Cancelled: {
            Order& order = orders_[event.order % kMaxOrders];
            Account& account = accounts_[order.account];
            if (order.side == Side::Buy) {
                account.cash += order.price * event.quantity;
                account.cash_reserved -= order.price * event.quantity;
            } else {
                account.shares += event.quantity;
                account.shares_reserved -= event.quantity;
            }
            reduce(order, event.quantity);
            break;
        }
        case EventType::Reset:
            levels_ = {};
            orders_ = {};
            accounts_ = {};
            for (auto& list : open_) list.clear();
            last_price_ = 0;
            break;
    }
}

void Mirror::accept(const Event& event) {
    orders_[event.order % kMaxOrders] = {.id = event.order,
                                         .account = event.account,
                                         .side = event.side,
                                         .price = event.price,
                                         .remaining = event.quantity};
    book(event.side)[event.price] += event.quantity;
    open_[event.account].push_back(event.order);
    Account& account = accounts_[event.account];
    ++account.open_orders;
    if (event.side == Side::Buy) {
        account.cash -= event.price * event.quantity;
        account.cash_reserved += event.price * event.quantity;
    } else {
        account.shares -= event.quantity;
        account.shares_reserved += event.quantity;
    }
}

void Mirror::fill(OrderId id, Price trade_price, Quantity quantity) {
    Order& order = orders_[id % kMaxOrders];
    Account& account = accounts_[order.account];
    if (order.side == Side::Buy) {
        account.cash_reserved -= order.price * quantity;
        account.cash += (order.price - trade_price) * quantity;
        account.shares += quantity;
    } else {
        account.shares_reserved -= quantity;
        account.cash += trade_price * quantity;
    }
    reduce(order, quantity);
}

// Takes quantity off an order and its level. An order with nothing left is gone.
void Mirror::reduce(Order& order, Quantity quantity) {
    book(order.side)[order.price] -= quantity;
    order.remaining -= quantity;
    if (order.remaining != 0) return;
    std::erase(open_[order.account], order.id);
    --accounts_[order.account].open_orders;
    order = {};
}

Price Mirror::best(Side side) const {
    const Levels& levels = book(side);
    if (side == Side::Buy) {
        for (Price price = kMaxPrice; price >= kMinPrice; --price) {
            if (levels[price] != 0) return price;
        }
    } else {
        for (Price price = kMinPrice; price <= kMaxPrice; ++price) {
            if (levels[price] != 0) return price;
        }
    }
    return 0;
}

}  // namespace exchange
