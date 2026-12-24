// The chip's one connection to the outside: Wi-Fi, then an encrypted WebSocket to the relay. All of
// it runs on core 0. It moves frames between that connection and the ChipSession.
#pragma once

#include "exchange/chip_session.hpp"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

namespace network {

// Starts connecting and returns at once. Call it once, from core 0, because Wi-Fi interrupts stay on
// the core that starts them. Lost connections are retried forever. The Wi-Fi details, the relay's
// address and certificate and the chip's token come from the settings partition, see provision.py.
// engine is woken whenever there are new commands or new room for events.
void start(exchange::ChipSession& session, TaskHandle_t engine);

// For the engine task only. Neither one waits.
void wake();                                 // there are new events to send
void report(const exchange::Stats& stats);  // adds what core 0 knows and sends it

}  // namespace network
