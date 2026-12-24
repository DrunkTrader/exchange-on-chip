// The engine itself: checks, matching, the book and the balances. See exchange.hpp for the types.
#include "exchange/exchange.hpp"

#include <algorithm>
#include <bit>

namespace exchange {
namespace {

constexpr std::uint16_t kNull = 0xFFFF;  // no slot. 0 is a real one
constexpr unsigned kSlotBits = 12;
constexpr std::uint32_t kSlotMask = (1u << kSlotBits) - 1;
constexpr std::uint32_t kGenerationMask = (1u << 20) - 1;

static_assert(kMaxOrders == kSlotMask + 1);

Side opposite(Side side) { return side == Side::Buy ? Side::Sell : Side::Buy; }

// True if an order with this limit can trade at the best opposite price. 0 means there is none.
bool crosses(Side side, Price limit, Price best_opposite) {
    if (best_opposite == 0) return false;
    return side == Side::Buy ? best_opposite <= limit : best_opposite >= limit;
}

}  // namespace

void Exchange::Bitmap::set(Price price) {
    words[price / 32] |= 1u << (price % 32);
    summary |= 1u << (price / 32);
}

void Exchange::Bitmap::clear(Price price) {
    words[price / 32] &= ~(1u << (price % 32));
    if (words[price / 32] == 0) summary &= ~(1u << (price / 32));
}

Price Exchange::Bitmap::lowest() const {
    const int word = std::countr_zero(summary);
    return static_cast<Price>(word * 32 + std::countr_zero(words[word]));
}

Price Exchange::Bitmap::highest() const {
    const int word = 31 - std::countl_zero(summary);
    return static_cast<Price>(word * 32 + 31 - std::countl_zero(words[word]));
}

// Only here do generations start at 0. clear() keeps them.
Exchange::Exchange() : event_count_{0}, orders_{}, events_{} { clear(); }

std::span<const Event> Exchange::apply(const Command& command) {
    event_count_ = 0;
    switch (command.type) {
        case CommandType::OpenAccount: open_account(command); break;
        case CommandType::CloseAccount: close_account(command); break;
        case CommandType::NewOrder: new_order(command); break;
        case CommandType::Cancel: cancel_order(command); break;
        case CommandType::Reset:
            clear();
            emit({.type = EventType::Reset});
            break;
    }
    return {events_.data(), event_count_};
}

std::uint32_t Exchange::level_quantity(Side side, Price price) const {
    return book(side).levels[price].quantity;
}

Price Exchange::best_price(Side side) const {
    const Bitmap& occupied = book(side).occupied;
    if (occupied.summary == 0) return 0;
    return side == Side::Buy ? occupied.highest() : occupied.lowest();
}

std::size_t Exchange::free_slots() const {
    std::size_t count = 0;
    for (std::uint16_t slot = free_head_; slot != kNull; slot = orders_[slot].next) ++count;
    return count;
}

// Fills the arrays in place. Assigning a whole new book could build it on the chip's small stack.
// Generations are kept, so IDs from before a reset stay stale. Slot 0 is handed out first again,
// so a run after a reset does not depend on the order in which slots were freed before it.
void Exchange::clear() {
    for (BookSide& side : book_) {
        side.levels.fill({.quantity = 0, .head = kNull, .tail = kNull});
        side.occupied = {};
    }
    accounts_.fill({});
    totals_ = {};
    open_orders_ = 0;
    for (std::uint16_t slot = 0; slot < kMaxOrders; ++slot) {
        orders_[slot].in_use = false;
        orders_[slot].next = static_cast<std::uint16_t>(slot + 1);
    }
    orders_.back().next = kNull;
    free_head_ = 0;
}

void Exchange::open_account(const Command& command) {
    if (command.account >= kMaxAccounts) return reject(command, Reason::UnknownAccount);
    if (is_open(command.account)) return reject(command, Reason::AccountInUse);

    accounts_[command.account] = {.cash = kStartingCash, .shares = kStartingShares, .open = true};
    totals_.cash_issued += kStartingCash;
    totals_.shares_issued += kStartingShares;
    emit({.type = EventType::AccountOpened, .account = command.account});
}

// Scans the pool, because a linked list per account would cost 16 KB more RAM (D07).
// Stops at the account's last order. The scan order also fixes the order of the events.
// The inner loop is the longest work in the engine. It tests the account first, because that alone
// skips almost every slot. It needs no bound, because an open order is still ahead of it.
void Exchange::close_account(const Command& command) {
    if (!is_open(command.account)) return reject(command, Reason::UnknownAccount);

    Account& account = accounts_[command.account];
    std::size_t next = 0;
    while (account.open_orders > 0) {
        std::size_t i;
        do {
            i = next++;
        } while (orders_[i].account != command.account || !orders_[i].in_use);
        const auto slot = static_cast<std::uint16_t>(i);
        remove_from_book(slot);
        cancel(slot, Reason::AccountClosing);
    }
    totals_.cash_retired += account.cash;
    totals_.shares_retired += account.shares;
    account = {};
    emit({.type = EventType::AccountClosed, .account = command.account});
}

// The order takes a pool slot before matching, even if it never rests, so that every trade can name
// it by ID. The price is that a full pool rejects orders that would have filled at once.
void Exchange::new_order(const Command& command) {
    const Price limit = effective_limit(command);
    const Reason problem = check_new_order(command, limit);
    if (problem != Reason::None) return reject(command, problem);

    const std::uint16_t slot = allocate(command, limit);
    const Order& order = orders_[slot];
    reserve(order, order.remaining);
    emit({.type = EventType::Accepted,
          .side = order.side,
          .account = order.account,
          .price = order.price,
          .quantity = order.remaining,
          .order = id_of(slot)});

    const Reason stopped = match(slot);
    if (order.remaining == 0) {
        free_slot(slot);
    } else if (stopped != Reason::None) {
        cancel(slot, stopped);
    } else if (command.order_type != OrderType::Limit) {
        cancel(slot, Reason::IocRemainder);
    } else {
        add_to_book(slot);
    }
}

void Exchange::cancel_order(const Command& command) {
    if (!is_open(command.account)) return reject(command, Reason::UnknownAccount);

    const auto slot = static_cast<std::uint16_t>(command.order & kSlotMask);
    if (!orders_[slot].in_use || id_of(slot) != command.order) {
        return reject(command, Reason::UnknownOrder);
    }
    if (orders_[slot].account != command.account) return reject(command, Reason::NotOwner);

    remove_from_book(slot);
    cancel(slot, Reason::Requested);
}

bool Exchange::is_open(AccountId id) const { return id < kMaxAccounts && accounts_[id].open; }

// A market order is an IOC with a limit 10% beyond the best opposite price. 0 means no liquidity.
Price Exchange::effective_limit(const Command& command) const {
    if (command.order_type != OrderType::Market) return command.price;
    const int best = best_price(opposite(command.side));
    if (best == 0) return 0;
    if (command.side == Side::Sell) return static_cast<Price>(best - best / 10);  // at least 1
    return static_cast<Price>(std::min<int>(best + best / 10, kMaxPrice));
}

// The first Reason that applies, in enum order, or None. limit comes from effective_limit().
// Everything that can fail is checked here, before any state changes, so nothing is ever undone.
Reason Exchange::check_new_order(const Command& command, Price limit) const {
    if (!is_open(command.account)) return Reason::UnknownAccount;
    if (command.quantity == 0 || command.quantity > kMaxQuantity) return Reason::BadQuantity;
    if (command.order_type == OrderType::Market) {
        if (limit == 0) return Reason::NoLiquidity;
    } else if (limit < kMinPrice || limit > kMaxPrice) {
        return Reason::BadPrice;
    }
    const Account& account = accounts_[command.account];
    if (account.open_orders >= kMaxOpenOrdersPerAccount) return Reason::TooManyOpenOrders;
    if (free_head_ == kNull) return Reason::BookFull;
    if (command.side == Side::Buy) {
        if (account.cash < limit * command.quantity) return Reason::InsufficientCash;
    } else if (account.shares < command.quantity) {
        return Reason::InsufficientShares;
    }
    return Reason::None;
}

// Takes the most recently freed slot. The generation goes up here and not on free, so clear() can
// drop live orders without touching it. It skips 0 when it wraps, which keeps ID 0 invalid.
std::uint16_t Exchange::allocate(const Command& command, Price limit) {
    const std::uint16_t slot = free_head_;
    Order& order = orders_[slot];
    free_head_ = order.next;

    order.generation = (order.generation + 1) & kGenerationMask;
    if (order.generation == 0) order.generation = 1;
    order.price = limit;
    order.remaining = command.quantity;
    order.account = command.account;
    order.side = command.side;
    order.in_use = true;

    ++open_orders_;
    ++accounts_[command.account].open_orders;
    return slot;
}

void Exchange::free_slot(std::uint16_t slot) {
    Order& order = orders_[slot];
    --open_orders_;
    --accounts_[order.account].open_orders;
    order.in_use = false;
    order.next = free_head_;
    free_head_ = slot;
}

OrderId Exchange::id_of(std::uint16_t slot) const {
    return orders_[slot].generation << kSlotBits | slot;
}

// Fills the incoming order until it is done or nothing crosses. Returns why it had to stop early,
// or None if what is left may rest. The fill cap is tested first, so it wins over a self-trade and
// over a remainder that no longer crosses.
Reason Exchange::match(std::uint16_t slot) {
    const Order& incoming = orders_[slot];
    const Side other = opposite(incoming.side);
    Price best = best_price(other);
    for (std::size_t fills = 0; incoming.remaining > 0; ++fills) {
        if (fills == kMaxFills) return Reason::FillLimit;
        if (!crosses(incoming.side, incoming.price, best)) return Reason::None;
        const std::uint16_t resting_slot = book(other).levels[best].head;
        if (orders_[resting_slot].account == incoming.account) return Reason::SelfTrade;
        trade(slot, resting_slot);
        // The best price only changes when its level runs empty.
        if (book(other).levels[best].head == kNull) best = best_price(other);
    }
    return Reason::None;
}

// One fill, at the resting order's price. Frees the resting order if it is done.
void Exchange::trade(std::uint16_t slot, std::uint16_t resting_slot) {
    Order& incoming = orders_[slot];
    Order& resting = orders_[resting_slot];
    BookSide& side = book(resting.side);
    Level& level = side.levels[resting.price];
    const Quantity quantity = std::min(incoming.remaining, resting.remaining);

    incoming.remaining -= quantity;
    resting.remaining -= quantity;
    level.quantity -= quantity;
    settle(incoming, resting.price, quantity);
    settle(resting, resting.price, quantity);
    emit({.type = EventType::Trade,
          .side = incoming.side,
          .account = incoming.account,
          .counterparty = resting.account,
          .price = resting.price,
          .quantity = quantity,
          .order = id_of(slot),
          .resting_order = id_of(resting_slot)});

    if (resting.remaining > 0) return;
    // A resting order that trades is always first in its queue, so this is a shorter
    // remove_from_book().
    level.head = resting.next;
    if (level.head == kNull) {
        level.tail = kNull;
        side.occupied.clear(resting.price);
    } else {
        orders_[level.head].prev = kNull;
    }
    free_slot(resting_slot);
}

// Ends an order that is not in the book: a remainder that never rested, or one just removed.
void Exchange::cancel(std::uint16_t slot, Reason reason) {
    const Order& order = orders_[slot];
    reserve(order, -order.remaining);
    emit({.type = EventType::Cancelled,
          .reason = reason,
          .side = order.side,
          .account = order.account,
          .price = order.price,
          .quantity = order.remaining,
          .order = id_of(slot)});
    free_slot(slot);
}

// Joins the back of the queue at its price. This is the time part of price-time priority.
void Exchange::add_to_book(std::uint16_t slot) {
    Order& order = orders_[slot];
    BookSide& side = book(order.side);
    Level& level = side.levels[order.price];

    order.prev = level.tail;
    order.next = kNull;
    (order.prev == kNull ? level.head : orders_[order.prev].next) = slot;
    level.tail = slot;
    level.quantity += order.remaining;
    side.occupied.set(order.price);
}

// Unlinks an order from anywhere in its queue in constant time.
void Exchange::remove_from_book(std::uint16_t slot) {
    const Order& order = orders_[slot];
    BookSide& side = book(order.side);
    Level& level = side.levels[order.price];

    (order.prev == kNull ? level.head : orders_[order.prev].next) = order.next;
    (order.next == kNull ? level.tail : orders_[order.next].prev) = order.prev;
    level.quantity -= order.remaining;
    if (level.head == kNull) side.occupied.clear(order.price);
}

// Moves what an order could spend out of the available balance. A negative quantity gives it back.
void Exchange::reserve(const Order& order, std::int32_t quantity) {
    Account& account = accounts_[order.account];
    if (order.side == Side::Buy) {
        account.cash -= order.price * quantity;
        account.cash_reserved += order.price * quantity;
    } else {
        account.shares -= quantity;
        account.shares_reserved += quantity;
    }
}

// Pays for one fill out of what the order reserved. A buyer gets back limit minus trade price.
void Exchange::settle(const Order& order, Price trade_price, Quantity quantity) {
    Account& account = accounts_[order.account];
    if (order.side == Side::Buy) {
        account.cash_reserved -= order.price * quantity;
        account.cash += (order.price - trade_price) * quantity;
        account.shares += quantity;
    } else {
        account.shares_reserved -= quantity;
        account.cash += trade_price * quantity;
    }
}

// Cannot overflow: kMaxEvents covers the largest command.
void Exchange::emit(const Event& event) { events_[event_count_++] = event; }

void Exchange::reject(const Command& command, Reason reason) {
    emit({.type = EventType::Rejected,
          .reason = reason,
          .account = command.account,
          .order = command.order});
}

}  // namespace exchange
