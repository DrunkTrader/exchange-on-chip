// All engine tests. First one short test per rule. Then a long random run that compares the engine
// with a slow, obvious reference engine after every command.
// Usage: engine_test [random commands, default 1000000]
#include <algorithm>
#include <array>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <list>
#include <map>
#include <memory>
#include <set>
#include <span>
#include <tuple>
#include <vector>

#include "check.hpp"
#include "exchange/exchange.hpp"
#include "exchange/golden.hpp"
#include "exchange/histogram.hpp"
#include "exchange/replay.hpp"

using namespace exchange;

namespace {

bool same(const Account& a, const Account& b) {
    const auto fields = [](const Account& x) {
        return std::tie(x.cash, x.cash_reserved, x.shares, x.shares_reserved, x.open_orders,
                        x.open);
    };
    return fields(a) == fields(b);
}

bool same(const Totals& a, const Totals& b) {
    return a.cash_issued == b.cash_issued && a.cash_retired == b.cash_retired &&
           a.shares_issued == b.shares_issued && a.shares_retired == b.shares_retired;
}

// ---------------------------------------------------------------------------------------------
// Unit tests
// ---------------------------------------------------------------------------------------------

using Events = std::span<const Event>;

// An exchange with accounts 0 to n-1 open. On the heap, because it is too big for the stack.
struct TestExchange {
    std::unique_ptr<Exchange> engine = std::make_unique<Exchange>();

    explicit TestExchange(AccountId accounts) {
        for (AccountId id = 0; id < accounts; ++id) open(id);
    }
    Events open(AccountId id) {
        return engine->apply({.type = CommandType::OpenAccount, .account = id});
    }
    Events close(AccountId id) {
        return engine->apply({.type = CommandType::CloseAccount, .account = id});
    }
    Events order(AccountId id, Side side, Price price, Quantity quantity,
                 OrderType type = OrderType::Limit) {
        return engine->apply({.type = CommandType::NewOrder,
                              .side = side,
                              .order_type = type,
                              .account = id,
                              .price = price,
                              .quantity = quantity});
    }
    Events cancel(AccountId id, OrderId order) {
        return engine->apply({.type = CommandType::Cancel, .account = id, .order = order});
    }
    // Places an order that must rest without trading.
    OrderId rest(AccountId id, Side side, Price price, Quantity quantity) {
        const Events events = order(id, side, price, quantity);
        CHECK(events.size() == 1 && events[0].type == EventType::Accepted);
        return events[0].order;
    }
    const Account& account(AccountId id) const { return engine->account(id); }
};

bool rejected(Events events, Reason reason) {
    return events.size() == 1 && events[0].type == EventType::Rejected &&
           events[0].reason == reason;
}

bool cancelled(const Event& event, Reason reason, Quantity quantity) {
    return event.type == EventType::Cancelled && event.reason == reason &&
           event.quantity == quantity;
}

bool traded(const Event& event, OrderId resting, Price price, Quantity quantity) {
    return event.type == EventType::Trade && event.resting_order == resting &&
           event.price == price && event.quantity == quantity;
}

bool balance(const Account& account, std::int64_t cash, std::int32_t cash_reserved,
             std::int32_t shares, std::int32_t shares_reserved) {
    return account.cash == cash && account.cash_reserved == cash_reserved &&
           account.shares == shares && account.shares_reserved == shares_reserved;
}

void test_partial_fill_and_price_improvement() {
    TestExchange x(2);
    const OrderId ask = x.rest(0, Side::Sell, 100, 10);

    Events events = x.order(1, Side::Buy, 110, 4);
    CHECK(events.size() == 2);
    CHECK(traded(events[1], ask, 100, 4));
    CHECK(x.engine->level_quantity(Side::Sell, 100) == 6);
    CHECK(balance(x.account(0), 100'400, 0, 190, 6));
    CHECK(balance(x.account(1), 99'600, 0, 204, 0));

    events = x.order(1, Side::Buy, 110, 10);
    CHECK(events.size() == 2);
    CHECK(traded(events[1], ask, 100, 6));
    CHECK(x.engine->best_price(Side::Sell) == 0);
    CHECK(x.engine->best_price(Side::Buy) == 110);
    CHECK(balance(x.account(1), 99'600 - 600 - 440, 440, 210, 0));
}

void test_price_time_priority() {
    TestExchange x(4);
    const OrderId worse = x.rest(0, Side::Sell, 101, 1);
    const OrderId first = x.rest(1, Side::Sell, 100, 1);
    const OrderId second = x.rest(2, Side::Sell, 100, 1);

    const Events events = x.order(3, Side::Buy, 101, 3);
    CHECK(events.size() == 4);
    CHECK(traded(events[1], first, 100, 1));
    CHECK(traded(events[2], second, 100, 1));
    CHECK(traded(events[3], worse, 101, 1));
}

void test_ioc_never_rests() {
    TestExchange x(2);
    Events events = x.order(1, Side::Buy, 100, 5, OrderType::Ioc);
    CHECK(events.size() == 2);
    CHECK(cancelled(events[1], Reason::IocRemainder, 5));

    x.rest(0, Side::Sell, 100, 3);
    events = x.order(1, Side::Buy, 100, 5, OrderType::Ioc);
    CHECK(events.size() == 3);
    CHECK(cancelled(events[2], Reason::IocRemainder, 2));
    CHECK(x.engine->open_orders() == 0);
    CHECK(balance(x.account(1), 99'700, 0, 203, 0));
}

void test_market_order() {
    TestExchange x(2);
    CHECK(rejected(x.order(1, Side::Buy, 100, 1, OrderType::Market), Reason::NoLiquidity));
    CHECK(rejected(x.order(1, Side::Sell, 100, 1, OrderType::Market), Reason::NoLiquidity));

    // The command's own price is junk here, to show that it is ignored.
    for (const Price price : std::array<Price, 3>{100, 110, 111}) x.rest(0, Side::Sell, price, 1);
    Events events = x.order(1, Side::Buy, 9999, 3, OrderType::Market);
    CHECK(events.size() == 4);
    CHECK(events[0].price == 110);
    CHECK(events[1].price == 100 && events[2].price == 110);
    CHECK(cancelled(events[3], Reason::IocRemainder, 1));

    for (const Price price : std::array<Price, 3>{99, 90, 89}) x.rest(0, Side::Buy, price, 1);
    events = x.order(1, Side::Sell, 0, 3, OrderType::Market);
    CHECK(events.size() == 4);
    CHECK(events[0].price == 90);
    CHECK(events[1].price == 99 && events[2].price == 90);
    CHECK(cancelled(events[3], Reason::IocRemainder, 1));
}

void test_market_price_stays_in_range() {
    TestExchange x(2);
    x.rest(0, Side::Sell, 1000, 1);
    CHECK(x.order(1, Side::Buy, 0, 1, OrderType::Market)[0].price == kMaxPrice);
    x.rest(0, Side::Buy, kMinPrice, 1);
    CHECK(x.order(1, Side::Sell, 0, 1, OrderType::Market)[0].price == kMinPrice);
}

void test_self_trade_cancels_the_incoming_order() {
    TestExchange x(2);
    const OrderId other = x.rest(1, Side::Sell, 100, 1);
    const OrderId own = x.rest(0, Side::Sell, 100, 1);

    const Events events = x.order(0, Side::Buy, 100, 5);
    CHECK(events.size() == 3);
    CHECK(traded(events[1], other, 100, 1));
    CHECK(cancelled(events[2], Reason::SelfTrade, 4));
    CHECK(x.engine->best_price(Side::Buy) == 0);
    CHECK(cancelled(x.cancel(0, own)[0], Reason::Requested, 1));
}

void test_fill_limit() {
    TestExchange x(3);
    const auto rest_64 = [&x] {
        for (int i = 0; i < 64; ++i) x.rest(i % 2 == 0 ? 0 : 1, Side::Sell, 100, 1);
    };
    rest_64();
    CHECK(x.order(2, Side::Buy, 100, 64).size() == 65);  // exactly 64 fills leave no remainder

    // The remainder does not rest, even though the book is empty by then.
    rest_64();
    const Events events = x.order(2, Side::Buy, 100, 65);
    CHECK(events.size() == kMaxEvents);
    CHECK(cancelled(events.back(), Reason::FillLimit, 1));
    CHECK(x.engine->open_orders() == 0);
}

// Both reasons apply after 64 fills: the cap is reached and the next resting order is our own.
void test_fill_limit_beats_self_trade() {
    TestExchange x(3);
    for (AccountId i = 0; i < 64; ++i) x.rest(i % 2, Side::Sell, 100, 1);
    x.rest(2, Side::Sell, 100, 1);
    const Events events = x.order(2, Side::Buy, 100, 65);
    CHECK(events.size() == kMaxEvents);
    CHECK(cancelled(events.back(), Reason::FillLimit, 1));
}

void test_stale_order_ids() {
    TestExchange x(1);
    const OrderId old_id = x.rest(0, Side::Buy, 10, 1);
    x.cancel(0, old_id);
    OrderId id = x.rest(0, Side::Buy, 10, 1);
    CHECK((id & 0xFFF) == (old_id & 0xFFF));
    CHECK(rejected(x.cancel(0, old_id), Reason::UnknownOrder));
    CHECK(rejected(x.cancel(0, 0), Reason::UnknownOrder));

    // Reuse the slot until its generation wraps. It must skip 0.
    while (id >> 12 != 0xFFFFF) {
        x.cancel(0, id);
        id = x.rest(0, Side::Buy, 10, 1);
    }
    x.cancel(0, id);
    CHECK(x.rest(0, Side::Buy, 10, 1) >> 12 == 1);
}

void test_only_the_owner_can_cancel() {
    TestExchange x(2);
    const OrderId id = x.rest(0, Side::Buy, 10, 7);
    CHECK(rejected(x.cancel(1, id), Reason::NotOwner));
    CHECK(rejected(x.cancel(2, id), Reason::UnknownAccount));
    CHECK(cancelled(x.cancel(0, id)[0], Reason::Requested, 7));
    CHECK(balance(x.account(0), kStartingCash, 0, kStartingShares, 0));
}

void test_open_order_cap() {
    TestExchange x(2);
    x.rest(1, Side::Sell, 100, 1);
    for (std::size_t i = 0; i < kMaxOpenOrdersPerAccount; ++i) x.rest(0, Side::Buy, 10, 1);
    for (const OrderType type : {OrderType::Limit, OrderType::Ioc, OrderType::Market}) {
        CHECK(rejected(x.order(0, Side::Buy, 100, 1, type), Reason::TooManyOpenOrders));
    }
}

void test_full_pool() {
    TestExchange x(129);
    OrderId last = 0;
    for (std::size_t i = 0; i < kMaxOrders; ++i) {
        last = x.rest(static_cast<AccountId>(i / 32), Side::Buy, 1, 1);
    }
    CHECK(x.engine->free_slots() == 0);
    // Each of these would trade at once, but there is no slot to give it an ID.
    for (const OrderType type : {OrderType::Limit, OrderType::Ioc, OrderType::Market}) {
        CHECK(rejected(x.order(128, Side::Sell, 1, 1, type), Reason::BookFull));
    }
    x.cancel(127, last);
    CHECK(x.order(128, Side::Sell, 1, 1).size() == 2);
}

void test_no_borrowing_or_short_selling() {
    TestExchange x(1);
    CHECK(rejected(x.order(0, Side::Buy, 101, 1000), Reason::InsufficientCash));
    const OrderId bid = x.rest(0, Side::Buy, 100, 1000);
    CHECK(balance(x.account(0), 0, 100'000, 200, 0));
    CHECK(rejected(x.order(0, Side::Buy, 1, 1), Reason::InsufficientCash));
    x.cancel(0, bid);

    CHECK(rejected(x.order(0, Side::Sell, 100, 201), Reason::InsufficientShares));
    x.rest(0, Side::Sell, 100, 200);
    CHECK(balance(x.account(0), 100'000, 0, 0, 200));
    CHECK(rejected(x.order(0, Side::Sell, 100, 1), Reason::InsufficientShares));
}

void test_price_and_quantity_limits() {
    TestExchange x(1);
    CHECK(rejected(x.order(0, Side::Buy, 0, 1), Reason::BadPrice));
    CHECK(rejected(x.order(0, Side::Buy, kMaxPrice + 1, 1), Reason::BadPrice));
    CHECK(rejected(x.order(0, Side::Buy, 1, 0), Reason::BadQuantity));
    CHECK(rejected(x.order(0, Side::Buy, 1, kMaxQuantity + 1), Reason::BadQuantity));
    x.rest(0, Side::Buy, kMinPrice, kMaxQuantity);
    x.rest(0, Side::Sell, kMaxPrice, 1);
}

void test_open_and_close_account() {
    TestExchange x(2);
    CHECK(rejected(x.open(0), Reason::AccountInUse));
    CHECK(rejected(x.open(kMaxAccounts), Reason::UnknownAccount));
    CHECK(rejected(x.close(5), Reason::UnknownAccount));
    CHECK(rejected(x.order(5, Side::Buy, 1, 1), Reason::UnknownAccount));

    x.rest(0, Side::Buy, 10, 3);
    x.rest(1, Side::Buy, 10, 4);
    x.rest(0, Side::Sell, 20, 5);
    const Events events = x.close(0);
    CHECK(events.size() == 3);
    CHECK(cancelled(events[0], Reason::AccountClosing, 3));
    CHECK(cancelled(events[1], Reason::AccountClosing, 5));
    CHECK(events[2].type == EventType::AccountClosed);
    CHECK(!x.account(0).open);
    CHECK(x.engine->open_orders() == 1);
    CHECK(x.engine->totals().cash_retired == kStartingCash);
    CHECK(x.engine->totals().shares_retired == kStartingShares);

    x.open(0);
    CHECK(balance(x.account(0), kStartingCash, 0, kStartingShares, 0));
}

void test_reset() {
    TestExchange x(1);
    const OrderId old_id = x.rest(0, Side::Buy, 10, 1);
    const Events events = x.engine->apply({.type = CommandType::Reset});
    CHECK(events.size() == 1 && events[0].type == EventType::Reset);
    CHECK(x.engine->best_price(Side::Buy) == 0);
    CHECK(x.engine->free_slots() == kMaxOrders);
    CHECK(x.engine->totals().cash_issued == 0);
    CHECK(!x.account(0).open);

    x.open(0);
    CHECK((x.rest(0, Side::Buy, 10, 1) & 0xFFF) == (old_id & 0xFFF));
    CHECK(rejected(x.cancel(0, old_id), Reason::UnknownOrder));
}

// The second order's slot is not reused after the reset, so its generation still matches.
void test_reset_ends_orders_in_unused_slots() {
    TestExchange x(1);
    x.rest(0, Side::Buy, 10, 1);
    const OrderId second = x.rest(0, Side::Buy, 10, 1);
    x.engine->apply({.type = CommandType::Reset});
    x.open(0);
    CHECK(rejected(x.cancel(0, second), Reason::UnknownOrder));
    CHECK(x.engine->open_orders() == 0);
    CHECK(balance(x.account(0), kStartingCash, 0, kStartingShares, 0));
}

// Percentiles against a sorted list: never too low, at most 1/16 too high.
void test_histogram() {
    Histogram histogram;
    CHECK(histogram.count() == 0 && histogram.max() == 0 && histogram.percentile(500) == 0);

    std::vector<std::uint32_t> samples;
    for (std::uint32_t i = 0; i < 64; ++i) samples.push_back(i);
    for (int bit = 6; bit < 32; ++bit) {
        const std::uint32_t power = 1u << bit;
        samples.insert(samples.end(), {power - 1, power, power + 1, power + power / 3});
    }
    samples.push_back(0xFFFFFFFF);
    for (const std::uint32_t sample : samples) histogram.add(sample);
    std::sort(samples.begin(), samples.end());

    CHECK(histogram.count() == samples.size() && histogram.max() == 0xFFFFFFFF);
    for (std::uint32_t per_mille = 1; per_mille <= 1000; ++per_mille) {
        const std::uint32_t exact = samples[(samples.size() * per_mille + 999) / 1000 - 1];
        const std::uint32_t reported = histogram.percentile(per_mille);
        CHECK(reported >= exact && reported - exact <= exact / 16);
    }
}

// ---------------------------------------------------------------------------------------------
// Reference engine
// ---------------------------------------------------------------------------------------------

// The same rules written the slow, obvious way with standard containers. It shares only the public
// types with the real engine. It stores what each account owns in total and adds up the reserved
// part from the open orders when asked, so a mistake in the engine's running balances shows up.
class Reference {
public:
    struct Order {
        OrderId id{};
        AccountId account{};
        Side side{};
        Price price{};
        int remaining{};
    };

    Reference() : generations_(kMaxOrders, 0) { reset(); }

    const std::vector<Event>& apply(const Command& command) {
        events_.clear();
        switch (command.type) {
            case CommandType::OpenAccount: open(command); break;
            case CommandType::CloseAccount: close(command); break;
            case CommandType::NewOrder: place(command); break;
            case CommandType::Cancel: cancel(command); break;
            case CommandType::Reset:
                reset();
                events_.push_back({.type = EventType::Reset});
                break;
        }
        return events_;
    }

    Account account(AccountId id) const {
        const Owner& owner = owners_[id];
        Account result{.open_orders = static_cast<std::uint8_t>(owner.slots.size()),
                       .open = owner.open};
        for (const std::uint16_t slot : owner.slots) {
            const Order& order = orders_.at(slot);
            if (order.side == Side::Buy) {
                result.cash_reserved += order.price * order.remaining;
            } else {
                result.shares_reserved += order.remaining;
            }
        }
        result.cash = owner.cash - result.cash_reserved;
        result.shares = static_cast<std::int32_t>(owner.shares - result.shares_reserved);
        return result;
    }

    Price best_price(Side side) const {
        const Levels& levels = side == Side::Buy ? bids_ : asks_;
        if (levels.empty()) return 0;
        return side == Side::Buy ? levels.rbegin()->first : levels.begin()->first;
    }

    const std::map<std::uint16_t, Order>& orders() const { return orders_; }
    const Totals& totals() const { return totals_; }

private:
    struct Owner {
        std::int64_t cash{};
        std::int64_t shares{};
        std::set<std::uint16_t> slots;  // sorted, so closing an account goes in slot order
        bool open{};
    };
    using Levels = std::map<Price, std::list<std::uint16_t>>;

    Levels& levels(Side side) { return side == Side::Buy ? bids_ : asks_; }
    bool known(AccountId id) const { return id < kMaxAccounts && owners_[id].open; }

    void reject(const Command& command, Reason reason) {
        events_.push_back({.type = EventType::Rejected,
                           .reason = reason,
                           .account = command.account,
                           .order = command.order});
    }

    void report_cancel(const Order& order, Reason reason) {
        events_.push_back({.type = EventType::Cancelled,
                           .reason = reason,
                           .side = order.side,
                           .account = order.account,
                           .price = order.price,
                           .quantity = static_cast<Quantity>(order.remaining),
                           .order = order.id});
    }

    void reset() {
        orders_.clear();
        bids_.clear();
        asks_.clear();
        owners_.assign(kMaxAccounts, {});
        totals_ = {};
        free_.clear();
        for (int slot = kMaxOrders - 1; slot >= 0; --slot) {
            free_.push_back(static_cast<std::uint16_t>(slot));
        }
    }

    void open(const Command& command) {
        if (command.account >= kMaxAccounts) return reject(command, Reason::UnknownAccount);
        if (known(command.account)) return reject(command, Reason::AccountInUse);
        owners_[command.account] = {kStartingCash, kStartingShares, {}, true};
        totals_.cash_issued += kStartingCash;
        totals_.shares_issued += kStartingShares;
        events_.push_back({.type = EventType::AccountOpened, .account = command.account});
    }

    void close(const Command& command) {
        if (!known(command.account)) return reject(command, Reason::UnknownAccount);
        Owner& owner = owners_[command.account];
        while (!owner.slots.empty()) {
            const std::uint16_t slot = *owner.slots.begin();
            report_cancel(orders_.at(slot), Reason::AccountClosing);
            remove(slot);
        }
        totals_.cash_retired += owner.cash;
        totals_.shares_retired += owner.shares;
        owner = {};
        events_.push_back({.type = EventType::AccountClosed, .account = command.account});
    }

    void cancel(const Command& command) {
        if (!known(command.account)) return reject(command, Reason::UnknownAccount);
        const auto slot = static_cast<std::uint16_t>(command.order % kMaxOrders);
        const auto found = orders_.find(slot);
        if (found == orders_.end() || found->second.id != command.order) {
            return reject(command, Reason::UnknownOrder);
        }
        if (found->second.account != command.account) return reject(command, Reason::NotOwner);
        report_cancel(found->second, Reason::Requested);
        remove(slot);
    }

    // Takes a resting order out of every container.
    void remove(std::uint16_t slot) {
        const Order order = orders_.at(slot);
        Levels& side = levels(order.side);
        side.at(order.price).remove(slot);
        if (side.at(order.price).empty()) side.erase(order.price);
        owners_[order.account].slots.erase(slot);
        orders_.erase(slot);
        free_.push_back(slot);
    }

    void place(const Command& command) {
        const bool buy = command.side == Side::Buy;
        const Side other = buy ? Side::Sell : Side::Buy;
        if (!known(command.account)) return reject(command, Reason::UnknownAccount);
        if (command.quantity < 1 || command.quantity > 1000) {
            return reject(command, Reason::BadQuantity);
        }
        int limit = command.price;
        if (command.order_type == OrderType::Market) {
            const int best = best_price(other);
            if (best == 0) return reject(command, Reason::NoLiquidity);
            limit = buy ? std::min(1023, best + best / 10) : best - best / 10;
        }
        if (limit < 1 || limit > 1023) return reject(command, Reason::BadPrice);

        const Account funds = account(command.account);
        if (funds.open_orders == 32) return reject(command, Reason::TooManyOpenOrders);
        if (free_.empty()) return reject(command, Reason::BookFull);
        if (buy && limit * command.quantity > funds.cash) {
            return reject(command, Reason::InsufficientCash);
        }
        if (!buy && command.quantity > funds.shares) {
            return reject(command, Reason::InsufficientShares);
        }

        const std::uint16_t slot = free_.back();
        free_.pop_back();
        std::uint32_t& generation = generations_[slot];
        generation = generation == 0xFFFFF ? 1 : generation + 1;
        Order order{static_cast<OrderId>(generation * kMaxOrders + slot), command.account,
                    command.side, static_cast<Price>(limit), command.quantity};
        events_.push_back({.type = EventType::Accepted,
                           .side = order.side,
                           .account = order.account,
                           .price = order.price,
                           .quantity = command.quantity,
                           .order = order.id});

        const Reason stopped = match(order);
        if (order.remaining > 0 && stopped == Reason::None &&
            command.order_type == OrderType::Limit) {
            orders_[slot] = order;
            levels(order.side)[order.price].push_back(slot);
            owners_[order.account].slots.insert(slot);
            return;
        }
        if (order.remaining > 0) {
            report_cancel(order, stopped == Reason::None ? Reason::IocRemainder : stopped);
        }
        free_.push_back(slot);
    }

    Reason match(Order& order) {
        const bool buy = order.side == Side::Buy;
        const Side other = buy ? Side::Sell : Side::Buy;
        int fills = 0;
        while (order.remaining > 0) {
            if (fills == 64) return Reason::FillLimit;
            const Price best = best_price(other);
            if (best == 0 || (buy && best > order.price) || (!buy && best < order.price)) break;
            const std::uint16_t slot = levels(other).at(best).front();
            Order& resting = orders_.at(slot);
            if (resting.account == order.account) return Reason::SelfTrade;

            const int quantity = std::min(order.remaining, resting.remaining);
            Owner& buyer = owners_[buy ? order.account : resting.account];
            Owner& seller = owners_[buy ? resting.account : order.account];
            buyer.cash -= best * quantity;
            seller.cash += best * quantity;
            buyer.shares += quantity;
            seller.shares -= quantity;
            order.remaining -= quantity;
            resting.remaining -= quantity;
            events_.push_back({.type = EventType::Trade,
                               .side = order.side,
                               .account = order.account,
                               .counterparty = resting.account,
                               .price = best,
                               .quantity = static_cast<Quantity>(quantity),
                               .order = order.id,
                               .resting_order = resting.id});
            if (resting.remaining == 0) remove(slot);
            ++fills;
        }
        return Reason::None;
    }

    std::map<std::uint16_t, Order> orders_;  // resting orders by pool slot
    Levels bids_;
    Levels asks_;
    std::vector<Owner> owners_;
    std::vector<std::uint16_t> free_;  // a stack, like the engine's free list
    std::vector<std::uint32_t> generations_;
    Totals totals_;
    std::vector<Event> events_;
};

// ---------------------------------------------------------------------------------------------
// Random comparison
// ---------------------------------------------------------------------------------------------

constexpr std::uint64_t kFullCheckEvery = 1000;

constexpr const char* kReasonNames[] = {
    "None", "UnknownAccount", "BadQuantity", "BadPrice", "NoLiquidity", "TooManyOpenOrders",
    "BookFull", "InsufficientCash", "InsufficientShares", "AccountInUse", "UnknownOrder",
    "NotOwner", "Requested", "IocRemainder", "SelfTrade", "FillLimit", "AccountClosing"};
static_assert(std::size(kReasonNames) == static_cast<std::size_t>(Reason::AccountClosing) + 1);

// Every balance, level and slot. Too slow to run after each command.
void check_full_state(const Exchange& engine, const Reference& reference) {
    CHECK(engine.open_orders() + engine.free_slots() == kMaxOrders);
    CHECK(engine.open_orders() == reference.orders().size());

    std::int64_t cash = 0;
    std::int64_t shares = 0;
    for (AccountId id = 0; id < kMaxAccounts; ++id) {
        const Account& account = engine.account(id);
        CHECK(same(account, reference.account(id)));
        CHECK(account.cash >= 0 && account.cash_reserved >= 0);
        CHECK(account.shares >= 0 && account.shares_reserved >= 0);
        cash += account.cash + account.cash_reserved;
        shares += account.shares + account.shares_reserved;
    }
    const Totals& totals = engine.totals();
    CHECK(same(totals, reference.totals()));
    CHECK(cash == totals.cash_issued - totals.cash_retired);
    CHECK(shares == totals.shares_issued - totals.shares_retired);

    std::map<std::pair<Side, Price>, std::uint32_t> sums;
    for (const auto& [slot, order] : reference.orders()) {
        sums[{order.side, order.price}] += static_cast<std::uint32_t>(order.remaining);
    }
    for (Price price = kMinPrice; price <= kMaxPrice; ++price) {
        for (const Side side : {Side::Buy, Side::Sell}) {
            const auto sum = sums.find({side, price});
            CHECK(engine.level_quantity(side, price) == (sum == sums.end() ? 0 : sum->second));
        }
    }
}

void check_step(const Exchange& engine, const Reference& reference, const Command& command) {
    const Price bid = engine.best_price(Side::Buy);
    const Price ask = engine.best_price(Side::Sell);
    CHECK(bid == reference.best_price(Side::Buy));
    CHECK(ask == reference.best_price(Side::Sell));
    CHECK(ask == 0 || bid < ask);  // never crossed
    if (command.account < kMaxAccounts) {
        CHECK(same(engine.account(command.account), reference.account(command.account)));
    }
}

void run_random_comparison(std::uint64_t commands) {
    const auto engine = std::make_unique<Exchange>();
    Reference reference;
    CommandGenerator generator(kDefaultSeed);
    EventHash hash;
    std::uint64_t reasons[std::size(kReasonNames)] = {};
    std::uint64_t trades = 0;

    for (random_step = 1; random_step <= commands; ++random_step) {
        const Command command = generator.next();
        const Events actual = engine->apply(command);
        const std::vector<Event>& expected = reference.apply(command);
        CHECK(std::equal(actual.begin(), actual.end(), expected.begin(), expected.end()));
        check_step(*engine, reference, command);
        if (random_step % kFullCheckEvery == 0) check_full_state(*engine, reference);

        generator.observe(actual);
        hash.add(actual);
        if (random_step == kGoldenCommands) CHECK(hash.value() == kGoldenHash);
        for (const Event& event : actual) {
            ++reasons[static_cast<std::size_t>(event.reason)];
            if (event.type == EventType::Trade) ++trades;
        }
    }
    random_step = commands;  // the loop leaves it one higher
    check_full_state(*engine, reference);

    std::printf("seed %" PRIu64 ", %" PRIu64 " commands, %" PRIu64 " trades\n", kDefaultSeed,
                commands, trades);
    std::printf("event hash %016" PRIx64 "\n", hash.value());
    for (std::size_t i = 1; i < std::size(reasons); ++i) {
        std::printf("  %-18s %" PRIu64 "\n", kReasonNames[i], reasons[i]);
    }
    for (std::size_t i = 1; i < std::size(reasons); ++i) CHECK(reasons[i] > 0);
}

}  // namespace

int main(int argc, char** argv) {
    const std::uint64_t commands = argc > 1 ? std::strtoull(argv[1], nullptr, 10) : 1'000'000;

    test_partial_fill_and_price_improvement();
    test_price_time_priority();
    test_ioc_never_rests();
    test_market_order();
    test_market_price_stays_in_range();
    test_self_trade_cancels_the_incoming_order();
    test_fill_limit();
    test_fill_limit_beats_self_trade();
    test_stale_order_ids();
    test_only_the_owner_can_cancel();
    test_open_order_cap();
    test_full_pool();
    test_no_borrowing_or_short_selling();
    test_price_and_quantity_limits();
    test_open_and_close_account();
    test_reset();
    test_reset_ends_orders_in_unused_slots();
    test_histogram();
    std::printf("unit tests passed\n");

    run_random_comparison(commands);
    std::printf("random comparison passed, full state checked every %" PRIu64 " commands\n",
                kFullCheckEvery);
}
