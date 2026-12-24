// Tests of everything between the browser code and the engine: the bytes, the queue between the
// cores, and the conversation of relay and chip over a connection that keeps breaking.
// Usage: protocol_test [random commands, default 200000]
#include <algorithm>
#include <array>
#include <deque>
#include <memory>
#include <random>
#include <thread>
#include <tuple>
#include <vector>

#include "check.hpp"
#include "exchange/chip_session.hpp"
#include "exchange/messages.hpp"
#include "exchange/replay.hpp"
#include "exchange/spsc_queue.hpp"
#include "mirror.hpp"
#include "relay_session.hpp"

using namespace exchange;

namespace {

using Frame = std::vector<std::uint8_t>;
using Buffer = std::array<std::uint8_t, kMaxFrame>;

std::mt19937 engine_of_chance{1};
// 32 bits everywhere. The type behind mt19937 is wider on Linux.
std::uint32_t rng() { return static_cast<std::uint32_t>(engine_of_chance()); }
std::uint32_t below(std::uint32_t n) { return rng() % n; }

// Decodes with every message type allowed and writes what was accepted back into bytes.
bool decode_and_encode(std::span<const std::uint8_t> in, Frame& out) {
    Buffer buffer;
    FrameWriter writer{buffer};
    const bool ok = read_frame<RelayHello, Command, Ack, ChipHello, EventRecord, Stats>(
        in, [&](std::uint32_t sequence, const auto& body) { return writer.add(sequence, body); });
    out.assign(writer.frame().begin(), writer.frame().end());
    return ok;
}

// The layout in docs/PROTOCOL.md, byte by byte. A change that breaks an old chip fails here.
void test_exact_bytes() {
    Buffer buffer;
    FrameWriter writer{buffer};
    CHECK(writer.add(0x01020304, Command{.type = CommandType::NewOrder,
                                         .side = Side::Sell,
                                         .order_type = OrderType::Ioc,
                                         .account = 0x0102,
                                         .price = 0x0304,
                                         .quantity = 0x0506,
                                         .order = 0x0708090A}));
    const Frame expected{2, 13, 4, 3, 2, 1, 2, 1, 1, 2, 1, 4, 3, 6, 5, 0x0A, 9, 8, 7};
    CHECK(std::ranges::equal(writer.frame(), expected));

    // The engine trusts its enum fields, so a value without a name must stop here.
    Frame out;
    CHECK(decode_and_encode(expected, out));
    for (const std::size_t enum_field : {6, 7, 8}) {
        Frame bad = expected;
        bad[enum_field] = 5;
        CHECK(!decode_and_encode(bad, out));
    }
}

// Good frames survive. Damaged ones are refused or decode to something valid, and never read
// outside the buffer, which AddressSanitizer checks because each frame is its own heap block.
void test_hostile_bytes() {
    int refused = 0;
    constexpr int kRounds = 300'000;
    for (int round = 0; round < kRounds; ++round) {
        Buffer buffer;
        FrameWriter writer{buffer};
        for (std::uint32_t n = 1 + below(4); n > 0; --n) {
            switch (below(6)) {
                case 0: writer.add(rng(), RelayHello{}); break;
                case 1: writer.add(rng(), Command{.price = 100, .quantity = 5}); break;
                case 2: writer.add(rng(), Ack{}); break;
                case 3: writer.add(rng(), ChipHello{.boot_id = rng()}); break;
                case 4:
                    writer.add(rng(), EventRecord{.last = true, .event = {.type = EventType::Trade}});
                    break;
                case 5: writer.add(rng(), Stats{.temperature_tenths = -55, .signal_dbm = -70}); break;
            }
        }
        const Frame good(writer.frame().begin(), writer.frame().end());
        Frame again;
        CHECK(decode_and_encode(good, again) && again == good);

        Frame bad = good;
        for (std::uint32_t n = 1 + below(3); n > 0; --n) {
            bad[below(static_cast<std::uint32_t>(bad.size()))] = static_cast<std::uint8_t>(rng());
        }
        bad.resize(below(static_cast<std::uint32_t>(bad.size()) + 1));
        if (!decode_and_encode(Frame(bad), again)) {
            ++refused;
        } else {
            CHECK(again == bad);  // whatever is accepted means exactly what the bytes say
        }
    }
    CHECK(refused > kRounds / 4);
}

// Two real threads. Each entry is two words that must match, so a torn or early read shows.
void test_queue() {
    struct Pair {
        std::uint32_t a, b;
    };
    static SpscQueue<Pair, 512> queue;
    constexpr std::uint32_t kCount = 1'000'000;
    std::thread producer([] {
        for (std::uint32_t i = 0; i < kCount; ++i) {
            while (queue.free() == 0) std::this_thread::yield();
            queue.push({i, ~i});
        }
    });
    for (std::uint32_t next = 0; next < kCount;) {
        const std::uint32_t end = queue.end();
        if (end == next) std::this_thread::yield();
        for (; next != end; ++next) CHECK(queue[next].a == next && queue[next].b == ~next);
        queue.release(end);
    }
    producer.join();
}

// ---------------------------------------------------------------------------------------------
// The whole path: relay session, a bad network, chip session, engine, and back into the mirror
// ---------------------------------------------------------------------------------------------

struct Chip {
    explicit Chip(std::uint32_t boot_id) : session{boot_id} {}
    ChipSession session;
    Exchange engine;
};

struct World : RelaySessionListener {
    std::unique_ptr<Chip> chip;
    std::unique_ptr<RelaySession> relay = std::make_unique<RelaySession>(*this);
    std::unique_ptr<Mirror> mirror;
    std::deque<Frame> to_chip, to_relay;  // frames on their way
    CommandGenerator generator{kDefaultSeed};
    std::uint32_t sent{}, busy{}, boots{}, answered{}, drops{}, reboots{}, relay_restarts{};
    std::uint32_t last_command{};
    std::deque<Command> expected;  // sent, not yet run by the chip
    std::vector<Event> answer;  // of the command being received

    void on_new_boot() override {
        ++boots;
        // What the chip had already taken still runs, also when the relay is the one that is new.
        expected.resize(chip->session.commands_waiting());
        expected.push_back({.type = CommandType::Reset});
        answer.clear();
    }
    void on_stats(const Stats&) override {}
    void on_event(const EventRecord& record) override {
        if (record.event.type == EventType::Reset) mirror = std::make_unique<Mirror>();
        mirror->apply(record.event);
        answer.push_back(record.event);
        if (!record.last) return;
        CHECK(record.command - last_command == 1 || record.event.type == EventType::Reset);
        last_command = record.command;
        generator.observe(answer);
        answer.clear();
        ++answered;
    }

    void send(Command command) {
        command.account %= kMaxAccounts;  // the relay never uses an account that cannot exist
        if (relay->send(command)) expected.push_back(command), ++sent;
        else ++busy;
    }
    // Every command that was sent, once, in order, unchanged.
    std::span<const Event> run(const Command& command) {
        CHECK(!expected.empty());
        const auto fields = [](const Command& c) {
            return std::tie(c.type, c.side, c.order_type, c.account, c.price, c.quantity, c.order);
        };
        CHECK(fields(command) == fields(expected.front()));
        expected.pop_front();
        return chip->engine.apply(command);
    }
    void connect() {
        to_chip.clear();
        to_relay.clear();
        chip->session.connected();
        relay->connected();
    }
    void reboot() {
        chip = std::make_unique<Chip>(rng());
        answer.clear();
        ++reboots;
        connect();
    }
    void restart_relay() {
        chip->session.disconnected();
        relay = std::make_unique<RelaySession>(*this);
        ++relay_restarts;
        connect();
    }
    void drop() {
        chip->session.disconnected();
        relay->disconnected();
        ++drops;
        connect();
    }

    // One random step of one of the parties, so every order of steps comes up.
    void step() {
        Buffer buffer;
        switch (below(4)) {
            case 0:
                for (std::uint32_t n = below(20); n > 0; --n) {
                    chip->session.process_next([this](const Command& c) { return run(c); });
                }
                break;
            case 1: {
                const auto frame = chip->session.next_frame(buffer);
                if (!frame.empty()) to_relay.emplace_back(frame.begin(), frame.end());
                break;
            }
            case 2: {
                const auto frame = relay->next_frame(buffer);
                if (!frame.empty()) to_chip.emplace_back(frame.begin(), frame.end());
                break;
            }
            case 3:
                if (!to_chip.empty()) {
                    CHECK(chip->session.receive(to_chip.front()));
                    to_chip.pop_front();
                }
                if (!to_relay.empty()) {
                    CHECK(relay->receive(to_relay.front()));
                    to_relay.pop_front();
                }
                break;
        }
    }

    // With nothing left on the way, the relay's copy must be exactly what the chip has.
    void compare() {
        const Exchange& engine = chip->engine;
        for (AccountId id = 0; id < kMaxAccounts; ++id) {
            const auto fields = [](const Account& a) {
                return std::tie(a.cash, a.cash_reserved, a.shares, a.shares_reserved,
                                a.open_orders, a.open);
            };
            CHECK(fields(engine.account(id)) == fields(mirror->account(id)));
            CHECK(mirror->orders_of(id).size() == mirror->account(id).open_orders);
        }
        for (const Side side : {Side::Buy, Side::Sell}) {
            for (Price price = 0; price <= kMaxPrice; ++price) {
                CHECK(engine.level_quantity(side, price) == mirror->level(side, price));
            }
            CHECK(engine.best_price(side) == mirror->best(side));
        }
    }
};

void test_conversation(std::uint32_t commands) {
    auto world = std::make_unique<World>();
    world->reboot();
    for (random_step = 0; world->sent < commands; ++random_step) {
        // The generator needs answers for its cancels, so commands leave in bursts, not in lockstep.
        for (std::uint32_t n = below(120); n > 0 && world->relay->ready(); --n) {
            world->send(world->generator.next());
        }
        for (int i = 0; i < 20; ++i) world->step();
        if (below(50) == 0) world->drop();
        if (below(1000) == 0) world->reboot();
        if (below(300) == 0) world->restart_relay();
        if (random_step % 1000 == 0) {
            while (!world->relay->ready() || world->relay->in_flight() != 0) world->step();
            world->compare();
        }
    }
    std::printf("conversation: %u commands, %u answered, %u refused as busy, %u drops, %u reboots, "
                "%u relay restarts\n",
                world->sent, world->answered, world->busy, world->drops, world->reboots,
                world->relay_restarts);
    CHECK(world->boots == world->reboots + world->relay_restarts);
    CHECK(world->drops > 20 && world->reboots > 3 && world->relay_restarts > 3 && world->busy > 0);
}

}  // namespace

int main(int argc, char** argv) {
    const auto commands =
        static_cast<std::uint32_t>(argc > 1 ? std::strtoul(argv[1], nullptr, 10) : 200'000);
    test_exact_bytes();
    test_hostile_bytes();
    test_queue();
    test_conversation(commands);
    std::printf("PASS\n");
}
