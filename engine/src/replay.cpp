// The command mix below is tuned so that a run reaches every Reason. engine_test checks that.
#include "exchange/replay.hpp"

namespace exchange {
namespace {

constexpr std::uint32_t kCycleSteps = 32'768;
constexpr std::uint32_t kFillEnd = 8'192;  // about twice the pool, so the pool fills up
constexpr std::uint32_t kActiveAccounts = 200;  // 200 * 32 orders is more than the pool holds
constexpr std::uint32_t kBandWidth = 20;
constexpr std::uint32_t kLastBand = kMaxPrice - kBandWidth + 1;

}  // namespace

void EventHash::add(std::span<const Event> events) {
    for (const Event& event : events) {
        add_bytes(static_cast<std::uint32_t>(event.type), 1);
        add_bytes(static_cast<std::uint32_t>(event.reason), 1);
        add_bytes(static_cast<std::uint32_t>(event.side), 1);
        add_bytes(event.account, 2);
        add_bytes(event.counterparty, 2);
        add_bytes(event.price, 2);
        add_bytes(event.quantity, 2);
        add_bytes(event.order, 4);
        add_bytes(event.resting_order, 4);
    }
}

void EventHash::add_bytes(std::uint32_t value, int count) {
    for (int i = 0; i < count; ++i) {
        hash_ ^= (value >> (8 * i)) & 0xFF;
        hash_ *= 0x100000001b3;
    }
}

// SplitMix64. The standard distributions give different numbers on MSVC and GCC.
std::uint32_t CommandGenerator::random() {
    state_ += 0x9e3779b97f4a7c15;
    std::uint64_t z = state_;
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9;
    z = (z ^ (z >> 27)) * 0x94d049bb133111eb;
    return static_cast<std::uint32_t>(z >> 32);
}

// Slightly uneven, which does not matter for tests.
std::uint32_t CommandGenerator::below(std::uint32_t limit) { return random() % limit; }

// Every random draw below is its own statement. C++ does not fix the order of two draws in one
// expression, so the PC and the chip could disagree.
Command CommandGenerator::next() {
    const std::uint32_t step = step_;
    step_ = (step_ + 1) % kCycleSteps;
    if (step == 0) {
        band_ = pick_band();
        return {.type = CommandType::Reset};
    }
    if (step <= kActiveAccounts) {
        return {.type = CommandType::OpenAccount, .account = static_cast<AccountId>(step - 1)};
    }
    return step < kFillEnd ? resting_order() : trading_command();
}

// An order that was accepted and caused nothing else is now resting, so it can be cancelled.
void CommandGenerator::observe(std::span<const Event> events) {
    if (events.size() != 1 || events[0].type != EventType::Accepted) return;
    recent_[recent_count_++ % recent_.size()] = {events[0].order, events[0].account};
}

// The lowest prices, then the highest, then anywhere.
Price CommandGenerator::pick_band() {
    switch (cycle_++ % 3) {
        case 0: return kMinPrice;
        case 1: return kLastBand;
        default: return static_cast<Price>(kMinPrice + below(kLastBand));
    }
}

// Now and then any ID, including ones the exchange does not have.
AccountId CommandGenerator::pick_account() {
    const std::uint32_t limit = one_in(256) ? 2 * kMaxAccounts : kActiveAccounts;
    return static_cast<AccountId>(below(limit));
}

// Buys use the lower half of the band and sells the upper half, so nothing trades.
Command CommandGenerator::resting_order() {
    Command command{.type = CommandType::NewOrder};
    command.side = one_in(2) ? Side::Buy : Side::Sell;
    command.account = pick_account();
    const std::uint32_t offset = below(kBandWidth / 2);
    const std::uint32_t half = command.side == Side::Buy ? 0 : kBandWidth / 2;
    command.price = static_cast<Price>(band_ + half + offset);
    command.quantity = static_cast<Quantity>(1 + below(3));
    return command;
}

// Out of 256: 2 closes, 4 opens, 84 cancels, 166 new orders.
Command CommandGenerator::trading_command() {
    const std::uint32_t kind = below(256);
    if (kind >= 90) return any_order();
    if (kind >= 6) return any_cancel();
    const AccountId account = pick_account();
    const CommandType type = kind >= 2 ? CommandType::OpenAccount : CommandType::CloseAccount;
    return {.type = type, .account = account};
}

// Quantities reach past 64 small orders, which is what hits the fill cap. A few prices and
// quantities are out of range on purpose.
Command CommandGenerator::any_order() {
    Command command{.type = CommandType::NewOrder};
    command.side = one_in(2) ? Side::Buy : Side::Sell;
    if (one_in(4)) command.order_type = OrderType::Ioc;
    if (one_in(4)) command.order_type = OrderType::Market;
    command.account = pick_account();
    command.price = static_cast<Price>(band_ + below(kBandWidth));
    if (one_in(64)) command.price = static_cast<Price>(below(kMaxPrice + 100));
    command.quantity = static_cast<Quantity>(1 + below(10));
    if (one_in(8)) command.quantity = static_cast<Quantity>(1 + below(250));
    if (one_in(64)) command.quantity = static_cast<Quantity>(below(kMaxQuantity + 100));
    return command;
}

// Mostly the owner cancelling a recent order. That order may already be gone.
Command CommandGenerator::any_cancel() {
    const RecentOrder& recent = recent_[below(static_cast<std::uint32_t>(recent_.size()))];
    Command command{.type = CommandType::Cancel, .account = recent.account, .order = recent.order};
    if (one_in(16)) command.account = pick_account();
    if (one_in(32)) command.order = random();
    return command;
}

}  // namespace exchange
