// Runs one command and measures it. Shared by the exchange and the benchmark.
#pragma once

#include <cstdint>
#include <span>

#include "esp_attr.h"
#include "esp_cpu.h"
#include "exchange/exchange.hpp"

// In RAM, so that the measured part cannot wait for the flash cache. Interrupts stay on, so a
// sample can include one.
IRAM_ATTR __attribute__((noinline)) static std::span<const exchange::Event> timed_apply(
    exchange::Exchange& engine, const exchange::Command& command, std::uint32_t& cycles) {
    const std::uint32_t start = esp_cpu_get_cycle_count();
    const std::span<const exchange::Event> events = engine.apply(command);
    cycles = esp_cpu_get_cycle_count() - start;
    return events;
}
