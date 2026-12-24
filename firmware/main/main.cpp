// The exchange. Core 1 runs the engine and nothing else. Core 0 runs Wi-Fi, TLS and the
// conversation with the relay. They meet only in the queues inside ChipSession.
#include <algorithm>
#include <atomic>
#include <cinttypes>
#include <cstdint>
#include <cstdio>

#include "esp_app_desc.h"
#include "esp_err.h"
#include "esp_random.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "exchange/chip_session.hpp"
#include "exchange/exchange.hpp"
#include "exchange/histogram.hpp"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "light.hpp"
#include "network.hpp"
#include "timed_apply.hpp"

using namespace exchange;

namespace {

constexpr BaseType_t kEngineCore = 1;
constexpr UBaseType_t kEnginePriority = 5;
constexpr std::uint32_t kEngineStackBytes = 4096;
constexpr std::int64_t kReportEveryUs = 1'000'000;

// Static, because a task stack is far too small for them.
Exchange engine;
Histogram cycles_used;  // all commands except Reset, since the start

// What core 1 alone knows. Core 0 adds the rest before it sends the report.
struct Report {
    Stats stats{};

    void count(const Command& command, std::span<const Event> events, std::uint32_t cycles) {
        ++stats.commands;
        if (command.type != CommandType::Reset) cycles_used.add(cycles);
        for (const Event& event : events) {
            if (event.type != EventType::Trade) continue;
            ++stats.trades;
            light::show(event.side);
        }
    }

    // Walking the histogram takes time, so it happens only when no command is waiting.
    void publish() {
        const auto ns = [](std::uint32_t cycles) {
            return static_cast<std::uint32_t>(std::uint64_t{cycles} * 1000 /
                                              esp_rom_get_cpu_ticks_per_us());
        };
        stats.open_orders = static_cast<std::uint16_t>(engine.open_orders());
        stats.p50_ns = ns(cycles_used.percentile(500));
        stats.p99_ns = ns(cycles_used.percentile(990));
        stats.p999_ns = ns(cycles_used.percentile(999));
        stats.max_ns = ns(cycles_used.max());
        network::report(stats);
    }
};

// Sleeps until core 0 has added commands or freed event space, or until a report is due. Sleeping
// is what lets the idle task run and keeps the watchdog quiet.
void engine_task(void* parameter) {
    ChipSession& session = *static_cast<ChipSession*>(parameter);
    Report report;
    Stats& stats = report.stats;
    const auto run = [&report](const Command& command) {
        std::uint32_t cycles = 0;
        const std::span<const Event> events = timed_apply(engine, command, cycles);
        report.count(command, events, cycles);
        return events;
    };
    std::int64_t next_report = esp_timer_get_time() + kReportEveryUs;
    for (;;) {
        stats.command_queue_peak = std::max(
            stats.command_queue_peak, static_cast<std::uint16_t>(session.commands_waiting()));
        bool worked = false;
        while (session.process_next(run)) worked = true;
        stats.event_queue_peak = std::max(stats.event_queue_peak,
                                          static_cast<std::uint16_t>(session.events_waiting()));
        if (worked) network::wake();
        if (esp_timer_get_time() >= next_report) {
            next_report += kReportEveryUs;
            report.publish();
        }
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(100));
    }
}

}  // namespace

extern "C" void app_main() {
    std::printf("\nexchange %s, %" PRIu32 " MHz\n", esp_app_get_description()->version,
                esp_rom_get_cpu_ticks_per_us());
    light::start();
    // A new number at every start tells the relay that the book in RAM is gone.
    static ChipSession session{esp_random()};
    TaskHandle_t task = nullptr;
    const BaseType_t created = xTaskCreatePinnedToCore(
        engine_task, "engine", kEngineStackBytes, &session, kEnginePriority, &task, kEngineCore);
    ESP_ERROR_CHECK(created == pdPASS ? ESP_OK : ESP_ERR_NO_MEM);
    network::start(session, task);
}
