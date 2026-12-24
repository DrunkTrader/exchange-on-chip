// Runs generated commands through the real engine only and prints the event hash.
// The chip will run the same seed and count, and must print the same hash.
// Usage: replay [commands, default 1000000] [seed, default 1]
#include <chrono>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <vector>

#include "exchange/exchange.hpp"
#include "exchange/replay.hpp"

using namespace exchange;

namespace {

Exchange engine;  // static, because it is too big for the stack

struct Recording {
    std::vector<Command> commands;
    std::uint64_t events{};
    std::uint64_t hash{};
};

Recording record(std::uint64_t count, std::uint64_t seed) {
    Recording recording;
    recording.commands.reserve(static_cast<std::size_t>(count));
    CommandGenerator generator(seed);
    EventHash hash;
    for (std::uint64_t i = 0; i < count; ++i) {
        const Command command = generator.next();
        const auto events = engine.apply(command);
        generator.observe(events);
        hash.add(events);
        recording.commands.push_back(command);
        recording.events += events.size();
    }
    recording.hash = hash.value();
    return recording;
}

// Runs the recorded commands again, so the time does not include making or hashing them.
// Order IDs differ from the first pass unless generations start over, so this needs a new engine.
double nanoseconds_per_command(const Recording& recording) {
    static Exchange fresh;
    std::uint64_t events = 0;
    const auto start = std::chrono::steady_clock::now();
    for (const Command& command : recording.commands) events += fresh.apply(command).size();
    const std::chrono::duration<double, std::nano> elapsed =
        std::chrono::steady_clock::now() - start;
    if (events != recording.events) {
        std::printf("FAILED: the second pass gave different events\n");
        std::exit(1);
    }
    return elapsed.count() / static_cast<double>(recording.commands.size());
}

}  // namespace

int main(int argc, char** argv) {
    const std::uint64_t count = argc > 1 ? std::strtoull(argv[1], nullptr, 10) : 1'000'000;
    const std::uint64_t seed = argc > 2 ? std::strtoull(argv[2], nullptr, 10) : kDefaultSeed;
    if (count == 0) {
        std::printf("usage: replay [commands] [seed]\n");
        return 1;
    }

    const Recording recording = record(count, seed);
    std::printf("seed %" PRIu64 ", %" PRIu64 " commands, %" PRIu64 " events\n", seed, count,
                recording.events);
    std::printf("event hash %016" PRIx64 "\n", recording.hash);
    std::printf("engine time %.1f ns per command, average over the run, about half are rejects\n",
                nanoseconds_per_command(recording));
}
