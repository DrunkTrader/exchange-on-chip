#include "relay_session.hpp"

namespace exchange {
namespace {

// Sequence numbers wrap around, so "before" means less than half the number range behind.
bool before(std::uint32_t a, std::uint32_t b) { return static_cast<std::int32_t>(a - b) < 0; }

}  // namespace

void RelaySession::connected() {
    ready_ = false;
    hello_due_ = false;
    ack_due_ = false;
}

std::optional<std::uint32_t> RelaySession::send(const Command& command) {
    if (!ready_ || pending_.size() >= kMaxUnanswered) return std::nullopt;
    // Until a Reset is answered, the chip may still hold commands this relay does not know of.
    if (!pending_.empty() && pending_.front().type == CommandType::Reset) return std::nullopt;
    pending_.push_back(command);
    return next_command() - 1;
}

bool RelaySession::receive(std::span<const std::uint8_t> frame) {
    return read_frame<ChipHello, EventRecord, Stats>(
        frame, [this](std::uint32_t sequence, const auto& message) { return on(sequence, message); });
}

std::span<const std::uint8_t> RelaySession::next_frame(std::span<std::uint8_t, kMaxFrame> buffer) {
    FrameWriter writer{buffer};
    if (!ready_) return writer.frame();
    if (hello_due_) {
        writer.add(next_event_, RelayHello{});
        hello_due_ = false;
        ack_due_ = false;
    }
    if (ack_due_) {
        writer.add(next_event_, Ack{});
        ack_due_ = false;
    }
    for (; sent_ != next_command(); ++sent_) {
        if (!writer.add(sent_, pending_[sent_ - first_pending_])) break;
    }
    return writer.frame();
}

bool RelaySession::on(std::uint32_t sequence, const ChipHello& hello) {
    if (ready_ || hello.version != kProtocolVersion) return false;
    if (hello.boot_id != boot_id_) {
        // A chip this relay has not met: the chip or the relay restarted. Old commands must not
        // reach it, because order IDs start over and could name somebody else's order.
        boot_id_ = hello.boot_id;
        season_ = sequence;
        next_event_ = hello.first_event;
        pending_.assign(1, {.type = CommandType::Reset});
        first_pending_ = sequence;
        listener_.on_new_boot();
    } else if (before(sequence, first_pending_) || before(next_command(), sequence)) {
        return false;  // the chip counts commands this relay never sent
    }
    // The chip took everything before sequence. The rest was lost on the way and goes out again.
    sent_ = sequence;
    ready_ = true;
    hello_due_ = true;
    return true;
}

bool RelaySession::on(std::uint32_t sequence, const EventRecord& record) {
    if (!ready_ || sequence != next_event_) return false;
    // The numbers below index arrays later, and a chip with a bug should not crash the relay.
    const Event& event = record.event;
    if (event.account >= kMaxAccounts || event.counterparty >= kMaxAccounts) return false;
    if (event.price > kMaxPrice) return false;
    ++next_event_;
    ack_due_ = true;
    if (before(record.command, season_)) return true;
    season_ = record.command;  // moves along, or it would look like the future after 2^31 commands
    if (record.command != first_pending_ || pending_.empty()) return false;
    if (record.last) {
        pending_.pop_front();
        ++first_pending_;
    }
    listener_.on_event(record);
    return true;
}

bool RelaySession::on(std::uint32_t, const Stats& stats) {
    if (ready_) listener_.on_stats(stats);
    return true;
}

}  // namespace exchange
