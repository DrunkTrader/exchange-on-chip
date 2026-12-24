// The relay's half of the conversation with the chip, without any network code.
#pragma once

#include <cstdint>
#include <deque>
#include <optional>
#include <span>

#include "exchange/chip_session.hpp"
#include "exchange/messages.hpp"

namespace exchange {

// What the session reports. Calls come from inside receive().
class RelaySessionListener {
public:
    virtual ~RelaySessionListener() = default;
    // The chip has a new boot_id, so its book and accounts are gone. A Reset is already queued.
    virtual void on_new_boot() = 0;
    // Each event exactly once and in order, whatever happened to the connection.
    virtual void on_event(const EventRecord& record) = 0;
    virtual void on_stats(const Stats& stats) = 0;
};

class RelaySession {
public:
    explicit RelaySession(RelaySessionListener& listener) : listener_{listener} {}

    void connected();
    void disconnected() { ready_ = false; }
    bool ready() const { return ready_; }  // the chip has said Hello on this connection

    // Commands sent or waiting that have no complete answer yet.
    std::size_t in_flight() const { return pending_.size(); }

    // Queues a command and returns its number, which its events will carry. Empty when the chip is
    // offline, has kMaxUnanswered commands already, or is busy with a Reset.
    std::optional<std::uint32_t> send(const Command& command);

    // False means close the connection: the other side broke the protocol or lost its place.
    bool receive(std::span<const std::uint8_t> frame);

    // Fills buffer with what should be sent next. Empty when there is nothing to send.
    std::span<const std::uint8_t> next_frame(std::span<std::uint8_t, kMaxFrame> buffer);

private:
    bool on(std::uint32_t sequence, const ChipHello& hello);
    bool on(std::uint32_t sequence, const EventRecord& record);
    bool on(std::uint32_t sequence, const Stats& stats);

    std::uint32_t next_command() const {
        return first_pending_ + static_cast<std::uint32_t>(pending_.size());
    }

    RelaySessionListener& listener_;
    std::optional<std::uint32_t> boot_id_;
    bool ready_{};
    bool hello_due_{};
    bool ack_due_{};

    // Commands without a complete answer, oldest first. Kept so they can be sent again.
    std::deque<Command> pending_;
    std::uint32_t first_pending_{};
    std::uint32_t sent_{};        // commands before this one were sent on this connection
    std::uint32_t next_event_{};  // the next event to deliver
    std::uint32_t season_{};      // events of commands before this one are not for this relay
};

}  // namespace exchange
