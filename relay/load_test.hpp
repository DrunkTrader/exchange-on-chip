// Pushes random commands through the chip as fast as the connection allows and checks every event.
// The engine is deterministic, so a second engine in this program knows each answer in advance.
#pragma once

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <optional>
#include <vector>

#include "exchange/exchange.hpp"
#include "exchange/replay.hpp"
#include "relay_session.hpp"

namespace exchange {

// The chip must be freshly started, because its order IDs depend on everything it ran before.
class LoadTest : private RelaySessionListener {
public:
    explicit LoadTest(std::uint32_t commands) : total_{commands} {}

    RelaySession& session() { return session_; }

    // Queues as many commands as fit. Call after every frame from the chip.
    void fill() {
        while (session_.ready() && made_ < total_) {
            if (!next_) {
                next_ = generator_.next();
                next_->account %= kMaxAccounts;  // the relay never uses an account that cannot exist
            }
            if (!session_.send(*next_)) return;
            expect(*next_);
            next_.reset();
            ++made_;
        }
    }

private:
    using Clock = std::chrono::steady_clock;

    void expect(const Command& command) {
        const auto events = engine_.apply(command);
        generator_.observe(events);
        expected_.insert(expected_.end(), events.begin(), events.end());
    }

    void on_new_boot() override {
        if (made_ != 0) fail("the chip restarted");
        expect({.type = CommandType::Reset});  // the session has queued one
        start_ = Clock::now();
    }

    void on_event(const EventRecord& record) override {
        if (expected_.empty() || !(record.event == expected_.front())) fail("a wrong event");
        expected_.pop_front();
        ++events_;
        if (!record.last || ++answered_ <= total_) return;  // the Reset makes one more
        const std::chrono::duration<double> seconds = Clock::now() - start_;
        std::printf("PASS: %u commands and %u events, all as predicted, in %.1f s, %.0f commands/s\n",
                    total_, events_, seconds.count(), total_ / seconds.count());
        std::exit(0);
    }

    void on_stats(const Stats& s) override {
        std::printf("%u answered, queue peaks %u and %u, p50 %u, p99 %u, p99.9 %u, max %u ns, "
                    "RAM %u, lowest %u, %.1f C\n",
                    answered_, s.command_queue_peak, s.event_queue_peak, s.p50_ns, s.p99_ns,
                    s.p999_ns, s.max_ns, s.free_ram, s.min_free_ram, s.temperature_tenths / 10.0);
    }

    [[noreturn]] void fail(const char* why) const {
        std::printf("FAIL: %s after %u commands\n", why, answered_);
        std::exit(1);
    }

    std::uint32_t total_;
    std::uint32_t made_{}, answered_{}, events_{};
    RelaySession session_{*this};
    Exchange engine_;
    CommandGenerator generator_{kDefaultSeed};
    std::optional<Command> next_;
    std::deque<Event> expected_;
    Clock::time_point start_{};
};

}  // namespace exchange
