// The benchmark, built instead of the exchange when EXCHANGE_BENCH is set. Replays the golden
// commands through the engine on core 1 without a network, checks the event hash against the PC's
// and prints how long apply() took.
#include <cinttypes>
#include <cstdint>
#include <cstdio>
#include <span>

#include "driver/temperature_sensor.h"
#include "esp_app_desc.h"
#include "esp_attr.h"
#include "esp_cpu.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_rom_sys.h"
#include "exchange/exchange.hpp"
#include "exchange/golden.hpp"
#include "exchange/histogram.hpp"
#include "exchange/replay.hpp"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "timed_apply.hpp"
#include "sdkconfig.h"

using namespace exchange;

namespace {

constexpr BaseType_t kEngineCore = 1;  // where the exchange runs it too
constexpr UBaseType_t kEnginePriority = 5;
constexpr std::uint32_t kEngineStackBytes = 8192;

// Commands between two pauses. The pause lets the idle task feed the watchdog, whose limit is 5 s.
constexpr std::uint64_t kBatch = 10'000;

// Latency in CPU cycles of one group of commands.
struct Row {
    const char* name;
    Histogram cycles{};
    std::uint64_t slowest{};  // index of the slowest command, from 0

    void add(std::uint32_t value, std::uint64_t index) {
        if (value > cycles.max()) slowest = index;
        cycles.add(value);
    }
};

// Static, because a task stack is far too small for them.
Exchange engine;
CommandGenerator generator{kDefaultSeed};
Row all{"all except Reset"};
Row no_close{"same, no CloseAccount"};
Row traded{"at least one trade"};
Row close{"CloseAccount"};
Row reset{"Reset"};

struct Result {
    std::uint64_t hash;
    std::uint64_t events;
    std::uint32_t rejected;
};

// Adds one command to every row it belongs to.
void record(CommandType type, std::span<const Event> events, std::uint32_t cycles,
            std::uint64_t index) {
    if (type == CommandType::Reset) return reset.add(cycles, index);
    all.add(cycles, index);
    if (type == CommandType::CloseAccount) return close.add(cycles, index);
    no_close.add(cycles, index);
    // Accepted always comes first, so a command that traded has its first trade in second place.
    if (events.size() > 1 && events[1].type == EventType::Trade) traded.add(cycles, index);
}

// Needs a newly constructed engine and generator, so it can run only once per boot.
Result replay() {
    EventHash hash;
    Result result{};
    for (std::uint64_t i = 0; i < kGoldenCommands; ++i) {
        const Command command = generator.next();
        std::uint32_t cycles = 0;
        const std::span<const Event> events = timed_apply(engine, command, cycles);
        record(command.type, events, cycles, i);
        generator.observe(events);
        hash.add(events);
        result.events += events.size();
        if (events[0].type == EventType::Rejected) ++result.rejected;
        if ((i + 1) % kBatch == 0) vTaskDelay(1);
    }
    result.hash = hash.value();
    return result;
}

// Cycles between two counter reads with nothing in between. Every sample includes this much.
IRAM_ATTR __attribute__((noinline)) Histogram counter_cost() {
    Histogram cost;
    for (int i = 0; i < 1000; ++i) {
        const std::uint32_t start = esp_cpu_get_cycle_count();
        cost.add(esp_cpu_get_cycle_count() - start);
    }
    return cost;
}

float chip_celsius() {
    temperature_sensor_handle_t sensor = nullptr;
    const temperature_sensor_config_t config = TEMPERATURE_SENSOR_CONFIG_DEFAULT(-10, 80);
    float celsius = 0;
    ESP_ERROR_CHECK(temperature_sensor_install(&config, &sensor));
    ESP_ERROR_CHECK(temperature_sensor_enable(sensor));
    ESP_ERROR_CHECK(temperature_sensor_get_celsius(sensor, &celsius));
    return celsius;
}

// The table in cycles when mhz is 0, else in ns.
void print_table(std::uint32_t mhz) {
    const auto unit = [mhz](std::uint32_t cycles) {
        return mhz == 0 ? std::uint64_t{cycles} : std::uint64_t{cycles} * 1000 / mhz;
    };
    std::printf("%-22s %8s %8s %8s %8s %8s  slowest\n", mhz == 0 ? "cycles" : "ns", "samples",
                "p50", "p99", "p99.9", "max");
    for (const Row* row : {&all, &no_close, &traded, &close, &reset}) {
        const Histogram& h = row->cycles;
        std::printf("%-22s %8" PRIu32 " %8" PRIu64 " %8" PRIu64 " %8" PRIu64 " %8" PRIu64
                    "  #%" PRIu64 "\n",
                    row->name, h.count(), unit(h.percentile(500)), unit(h.percentile(990)),
                    unit(h.percentile(999)), unit(h.max()), row->slowest);
    }
}

void engine_task(void*) {
    const Result result = replay();
    // Read before the report, because printf needs more stack than the replay.
    const UBaseType_t stack_free_replay = uxTaskGetStackHighWaterMark(nullptr);

    std::printf("event hash %016" PRIx64 ", expected %016" PRIx64 ": %s\n", result.hash,
                kGoldenHash, result.hash == kGoldenHash ? "PASS" : "FAIL");
    std::printf("%" PRIu64 " events, %" PRIu32 " commands rejected (%" PRIu32 "%% of all)\n\n",
                result.events, result.rejected,
                static_cast<std::uint32_t>(result.rejected * std::uint64_t{100} / kGoldenCommands));

    print_table(0);
    std::printf("\n");
    print_table(esp_rom_get_cpu_ticks_per_us());
    const Histogram cost = counter_cost();
    std::printf("counter read: p50 %" PRIu32 ", max %" PRIu32 " cycles, included in every sample\n",
                cost.percentile(500), cost.max());
    std::printf("p50 to p99.9 are at most 1/16 too high, max is exact, interrupts were on\n\n");

    constexpr std::uint32_t kInternal = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    std::printf("sizeof(Exchange) %zu bytes\n", sizeof(Exchange));
    std::printf("internal RAM free %zu, minimum %zu bytes\n", heap_caps_get_free_size(kInternal),
                heap_caps_get_minimum_free_size(kInternal));
    std::printf("chip temperature %.1f C\n", chip_celsius());
    std::printf("stack of %" PRIu32 " bytes, never used: %u after the replay, %u after the report\n",
                kEngineStackBytes, static_cast<unsigned>(stack_free_replay),
                static_cast<unsigned>(uxTaskGetStackHighWaterMark(nullptr)));
    std::printf("END OF REPORT\n");  // run_in_ram.py waits for this line
    vTaskDelete(nullptr);
}

}  // namespace

extern "C" void app_main() {
#if CONFIG_APP_BUILD_TYPE_RAM
    const char* build = "RAM build, all code in internal RAM";
#else
    const char* build = "flash build, engine code in internal RAM";
#endif
    std::printf("\nexchange %s, %s, %" PRIu32 " MHz\n", esp_app_get_description()->version, build,
                esp_rom_get_cpu_ticks_per_us());
    std::printf("replaying %" PRIu64 " commands, seed %" PRIu64 ", on core %d\n", kGoldenCommands,
                kDefaultSeed, static_cast<int>(kEngineCore));

    const BaseType_t created = xTaskCreatePinnedToCore(engine_task, "engine", kEngineStackBytes,
                                                       nullptr, kEnginePriority, nullptr,
                                                       kEngineCore);
    ESP_ERROR_CHECK(created == pdPASS ? ESP_OK : ESP_ERR_NO_MEM);
}
