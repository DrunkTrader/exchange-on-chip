// The matching engine and its accounts: one stock, one order book, no platform code.
// The same source runs on the PC and on the ESP32-S3. docs/DECISIONS.md explains the choices.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace exchange {

// Whole units of fake money. Integers, because rounding errors would create or lose money.
using Price = std::uint16_t;
using Quantity = std::uint16_t;
using AccountId = std::uint16_t;

// 20-bit generation, then 12-bit pool slot. 0 is never valid. The slot finds the order without a
// search. The generation changes each time the slot is reused, so an old ID does not match.
using OrderId = std::uint32_t;

inline constexpr Price kMinPrice = 1;
inline constexpr Price kMaxPrice = 1023;
inline constexpr Quantity kMaxQuantity = 1000;
inline constexpr std::size_t kMaxOrders = 4096;
inline constexpr std::size_t kMaxAccounts = 1024;
inline constexpr std::size_t kMaxOpenOrdersPerAccount = 32;
inline constexpr std::size_t kMaxFills = 64;  // per command, bounds its time and output
inline constexpr std::int64_t kStartingCash = 100'000;
inline constexpr std::int32_t kStartingShares = 200;

enum class Side : std::uint8_t { Buy, Sell };  // also the index into the two book sides

// Limit rests until cancelled. Ioc trades at once and cancels what is left. Market is an Ioc whose
// limit the engine sets 10% beyond the best opposite price.
enum class OrderType : std::uint8_t { Limit, Ioc, Market };

// Reset starts a new season: empty book, no accounts, totals back to zero.
enum class CommandType : std::uint8_t { OpenAccount, CloseAccount, NewOrder, Cancel, Reset };

// One request to the engine. Fields a command does not use do not change what it does, but a
// Rejected event repeats account and order as they were sent.
// The enum fields must hold named values. The code that decodes a message has to check that.
struct Command {
    CommandType type{};
    Side side{};            // NewOrder
    OrderType order_type{}; // NewOrder
    AccountId account{};    // all except Reset
    Price price{};          // NewOrder, ignored for Market
    Quantity quantity{};    // NewOrder
    OrderId order{};        // Cancel
};

// What happened. A command produces at least one event.
enum class EventType : std::uint8_t {
    AccountOpened,
    AccountClosed,
    Accepted,
    Rejected,
    Trade,
    Cancelled,
    Reset,
};

// Why an order was rejected or cancelled. None for every other event.
enum class Reason : std::uint8_t {
    None,
    // Rejected. NewOrder reports the first that applies, in this order.
    UnknownAccount,
    BadQuantity,
    BadPrice,
    NoLiquidity,
    TooManyOpenOrders,
    BookFull,
    InsufficientCash,
    InsufficientShares,
    // Rejected. Other commands.
    AccountInUse,
    UnknownOrder,
    NotOwner,
    // Cancelled.
    Requested,
    IocRemainder,
    SelfTrade,
    FillLimit,
    AccountClosing,
};

// One result. Fields that do not apply are zero.
// Accepted carries the limit in force, which for a market order is its protection price.
// Rejected carries only the reason, the account and the command's order ID.
struct Event {
    EventType type{};
    Reason reason{};
    Side side{};              // Trade: the incoming order's side
    AccountId account{};      // Trade: the incoming order's account
    AccountId counterparty{}; // Trade: the resting order's account
    Price price{};
    Quantity quantity{};      // Cancelled: the quantity that was cancelled
    OrderId order{};          // Trade: the incoming order
    OrderId resting_order{};  // Trade

    friend bool operator==(const Event&, const Event&) = default;
};

// Accepted, every fill, then one Cancelled. Closing an account needs fewer.
inline constexpr std::size_t kMaxEvents = 1 + kMaxFills + 1;
static_assert(kMaxEvents >= kMaxOpenOrdersPerAccount + 1);

// Money and shares of one visitor. A resting order moves what it could spend from available to
// reserved, so the same cash or share can never back two orders.
struct Account {
    std::int64_t cash{};  // available. 64-bit because recycled accounts keep adding new cash
    std::int32_t cash_reserved{};
    std::int32_t shares{};  // available
    std::int32_t shares_reserved{};
    std::uint8_t open_orders{};
    bool open{};
};

// All resting orders at one price on one side, oldest first. head and tail are pool slots.
struct Level {
    std::uint32_t quantity{};
    std::uint16_t head{};
    std::uint16_t tail{};
};

// Money and shares created by opening accounts and removed by closing them.
struct Totals {
    std::int64_t cash_issued{};
    std::int64_t cash_retired{};
    std::int64_t shares_issued{};
    std::int64_t shares_retired{};
};

// Single threaded and deterministic. Never allocates, never reads a clock or a random source.
// About 106 KB, so give it static storage. It does not fit on a stack.
class Exchange {
public:
    Exchange();  // an empty book and no open accounts

    // Runs one command to completion and returns what happened, in order. Bad input is answered
    // with a Rejected event and changes nothing. The events stay valid until the next call.
    std::span<const Event> apply(const Command& command);

    // These two do not check their arguments: id < kMaxAccounts, price <= kMaxPrice.
    const Account& account(AccountId id) const { return accounts_[id]; }
    std::uint32_t level_quantity(Side side, Price price) const;

    Price best_price(Side side) const;  // 0 when that side is empty
    std::size_t open_orders() const { return open_orders_; }
    std::size_t free_slots() const;     // walks the free list, so it is slow and meant for tests
    const Totals& totals() const { return totals_; }

private:
    // Links are 16-bit slots, not pointers. That keeps an order at 16 bytes on both a 32-bit chip
    // and a 64-bit PC. Doubly linked, so a cancel unlinks an order without walking its level.
    struct Order {
        std::uint32_t generation;
        Price price;
        Quantity remaining;
        AccountId account;
        std::uint16_t prev;
        std::uint16_t next;  // also links the free list
        Side side;
        bool in_use;
    };
    static_assert(sizeof(Order) == 16);

    // One bit per price, and one summary bit per non-empty word. The summary means the best price
    // takes two word reads. Without it, a nearly empty book would need up to 32.
    struct Bitmap {
        std::uint32_t summary{};
        std::array<std::uint32_t, 32> words{};

        void set(Price price);
        void clear(Price price);
        Price lowest() const;   // the bitmap must not be empty
        Price highest() const;  // the bitmap must not be empty
    };

    // Levels are indexed by price. Price 0 is unused, which saves a subtraction everywhere.
    struct BookSide {
        std::array<Level, kMaxPrice + 1> levels{};
        Bitmap occupied{};
    };

    void clear();  // empty book, no accounts, all slots free

    // One handler per command type.
    void open_account(const Command& command);
    void close_account(const Command& command);
    void new_order(const Command& command);
    void cancel_order(const Command& command);

    bool is_open(AccountId id) const;  // safe for any id
    Price effective_limit(const Command& command) const;
    Reason check_new_order(const Command& command, Price limit) const;

    // The order pool. allocate() needs a free slot.
    std::uint16_t allocate(const Command& command, Price limit);
    void free_slot(std::uint16_t slot);
    OrderId id_of(std::uint16_t slot) const;

    Reason match(std::uint16_t slot);
    void trade(std::uint16_t slot, std::uint16_t resting_slot);
    void cancel(std::uint16_t slot, Reason reason);  // not for an order still in the book
    void add_to_book(std::uint16_t slot);
    void remove_from_book(std::uint16_t slot);

    void reserve(const Order& order, std::int32_t quantity);  // negative releases
    void settle(const Order& order, Price trade_price, Quantity quantity);

    void emit(const Event& event);
    void reject(const Command& command, Reason reason);

    BookSide& book(Side side) { return book_[static_cast<std::size_t>(side)]; }
    const BookSide& book(Side side) const { return book_[static_cast<std::size_t>(side)]; }

    // The small members come first. The chip reaches the first 1 KB of an object with one
    // instruction, and anything behind the big arrays needs two more to work out its address.
    std::size_t event_count_;
    std::size_t open_orders_;
    std::uint16_t free_head_;
    Totals totals_;
    std::array<Order, kMaxOrders> orders_;
    std::array<BookSide, 2> book_;
    std::array<Account, kMaxAccounts> accounts_;
    std::array<Event, kMaxEvents> events_;
};

}  // namespace exchange
