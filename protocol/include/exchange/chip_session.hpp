// The chip's half of the conversation with the relay, without any platform code. It joins three
// things: frames from the network, the two queues between the cores, and the engine.
#pragma once

#include <cstdint>
#include <span>

#include "exchange/exchange.hpp"
#include "exchange/messages.hpp"
#include "exchange/spsc_queue.hpp"

namespace exchange {

// The most commands the relay may have without an answer.
inline constexpr std::uint32_t kMaxUnanswered = 256;
// Twice that, because a relay that restarts does not know what its predecessor left in this queue.
// It adds only a Reset and waits for the answer, so there is room for 256 restarts in a row.
inline constexpr std::uint32_t kCommandQueue = 2 * kMaxUnanswered;
// An event stays here until the relay confirms it, which is how a lost connection loses nothing.
inline constexpr std::uint32_t kEventQueue = 512;
static_assert(kEventQueue >= kMaxEvents);

// About 23 KB, so give it static storage.
class ChipSession {
public:
    explicit ChipSession(std::uint32_t boot_id) : boot_id_{boot_id} {}

    // Engine side, core 1 ------------------------------------------------------------------------

    // Takes one command, runs it through apply(const Command&) and queues its events. False when
    // there is no command, or no room for the most events a command can cause. Checking the room
    // first means an event is never dropped.
    template <class Apply> bool process_next(Apply&& apply) {
        const std::uint32_t number = commands_.begin();
        if (commands_.end() == number || events_.free() < kMaxEvents) return false;
        const Command command = commands_[number];
        // Give the slot back before the relay can see an answer and send a command for it.
        commands_.release(number + 1);
        const std::span<const Event> events = apply(command);
        for (const Event& event : events) {
            events_.push({.command = number, .last = &event == &events.back(), .event = event});
        }
        return true;
    }

    // Entries in use right now, as the engine side sees them.
    std::uint32_t commands_waiting() const { return commands_.end() - commands_.begin(); }
    std::uint32_t events_waiting() const { return kEventQueue - events_.free(); }

    // Network side, core 0. Not safe from two tasks at once --------------------------------------

    void connected();     // a new connection is open, nothing was sent on it yet
    void disconnected();

    // Handles one frame from the relay. False means the relay broke the protocol, so close the
    // connection. The next one starts clean.
    bool receive(std::span<const std::uint8_t> frame);

    // Fills buffer with what should be sent next. Empty when there is nothing to send. When a
    // frame could not be sent, close the connection. The next Hello starts at what arrived.
    std::span<const std::uint8_t> next_frame(std::span<std::uint8_t, kMaxFrame> buffer);

    bool ready() const { return phase_ == Phase::Ready; }  // both Hellos are through

private:
    enum class Phase : std::uint8_t { Offline, SendHello, AwaitHello, Ready };

    bool confirm(std::uint32_t next_event, std::uint32_t limit);
    bool on(std::uint32_t sequence, const RelayHello& hello);
    bool on(std::uint32_t sequence, const Command& command);
    bool on(std::uint32_t sequence, const Ack&);

    std::uint32_t boot_id_;
    Phase phase_{Phase::Offline};
    std::uint32_t sent_{};  // events before this one were sent on this connection
    SpscQueue<Command, kCommandQueue> commands_;
    SpscQueue<EventRecord, kEventQueue> events_;
};

}  // namespace exchange
