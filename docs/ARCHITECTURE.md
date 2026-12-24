# Architecture

One stock, one order book, up to 1,024 accounts. Browsers talk to a relay server, the relay talks to an ESP32-S3, and the engine on the ESP32-S3 decides every trade. The relay also serves the trading page.

```
browser --JSON--> relay (C++20, one thread) --bytes over TLS--> core 0 --queue--> core 1: engine
        <-------- sessions, limits, bots    <------------------ network <--queue--
```

The engine and the protocol are C++20 libraries without platform code. The PC tests, the relay and the chip compile the same source.

[PROTOCOL.md](PROTOCOL.md) describes the messages and what happens when a connection breaks. The reasons and tradeoffs are in [DECISIONS.md](DECISIONS.md). Measurements are in [RESULTS.md](RESULTS.md).

The [interactive version](https://exchange.drunktrader.dev/how-it-works) shows it in your browser: a running model of the board, the full system diagram, the inside of the ESP32-S3, a small engine to try, and the measured results.

## Where things are

| Path | Purpose |
|---|---|
| `engine/include/exchange/exchange.hpp`, `engine/src/exchange.cpp` | the engine |
| `engine/include/exchange/replay.hpp`, `engine/src/replay.cpp` | random commands and the event hash |
| `engine/include/exchange/golden.hpp` | the hash that the PC and the chip must both reach |
| `engine/include/exchange/histogram.hpp` | latency histogram |
| `protocol/include/exchange/messages.hpp` | the messages as fields and as bytes |
| `protocol/include/exchange/spsc_queue.hpp` | the queue between the two cores |
| `protocol/include/exchange/chip_session.hpp` | the chip's half of the conversation, and both queues |
| `relay/relay_session.hpp` | the relay's half: numbers, resends, new boot |
| `relay/mirror.hpp` | the relay's copy of the book, built from events |
| `relay/lobby.hpp` | visitors, accounts, limits, what each browser is told |
| `relay/bots.hpp`, `token_bucket.hpp`, `load_test.hpp` | the three bots, the rate limit, the check under load |
| `relay/main.cpp` | sockets, timers, secrets, the page's files |
| `web/` | the trading page: `index.html`, `style.css`, `app.js`, `theme.js` and the fonts |
| `tests/engine_test.cpp` | unit tests, reference engine, random comparison |
| `tests/protocol_test.cpp` | bytes, queue, and relay and chip over a connection that keeps breaking |
| `tests/relay_test.mjs`, `recovery_test.mjs` | two visitors and an attacker, a restart or a lost connection, against a running relay |
| `tests/page_test.mjs` | two phone-sized browsers trade with each other on the real page |
| `tools/replay.cpp` | runs a seed through the engine, prints hash and time |
| `firmware/main/main.cpp` | the engine's task on core 1 |
| `firmware/main/network.cpp` | Wi-Fi, the encrypted WebSocket and the sender, all on core 0 |
| `firmware/main/light.cpp` | flashes the board's light for each trade |
| `firmware/main/bench.cpp` | the benchmark, built instead of the exchange |
| `firmware/components/engine/` | compiles `engine/` and `protocol/` for the chip and places the engine in RAM |
| `firmware/sdkconfig.defaults` | settings for the chip |
| `firmware/bootloader_components/`, `check_bootloader_fix.py` | the fix this board's flash needs, and its check |
| `firmware/provision.py` | stores Wi-Fi details, relay address, certificate and token on the board |
| `firmware/read_report.py` | resets the board and prints what it says |
| `tools/make_secrets.py` | makes the relay's certificate and both tokens |
| `tools/hotspot.ps1`, `firewall.ps1` | a 2.4 GHz hotspot on a Windows PC, and the way through its firewall |
| `Dockerfile`, `compose.yaml` | the relay for a Linux server |
| `.github/workflows/` | the tests, and the pages on GitHub Pages |

## Data layout

Sizes come from the chip's compiler.

| Part | Bytes |
|---|---|
| Order pool, 4,096 orders of 16 bytes | 65,536 |
| Accounts, 1,024 of 24 bytes | 24,576 |
| Price levels, 2 sides of 1,024 levels of 8 bytes | 16,384 |
| Event buffer, 66 events of 20 bytes | 1,320 |
| `sizeof(Exchange)`, with bitmaps, totals and counters | 108,128 |
| Command queue, 512 of 16 bytes, and event queue, 512 of 28 bytes | 22,556 with counters |

A price level holds the first and last slot of a linked list of orders. A bitmap marks the prices that have orders. Free slots form a linked list too.

## How one command runs

`apply()` takes one command, finishes it, and returns its events. For a new order:

1. Check everything that can fail. A rejected command changes nothing.
2. Take a pool slot and reserve the cash or shares.
3. Match against the best opposite price, oldest order first, at the resting order's price.
4. Free the slot, cancel what is left, or rest it in the book.

## Rules

- Checks run in the order of the `Reason` enum. The first that fails is reported.
- A market order is an IOC with a limit 10% beyond the best opposite price, at most 1023.
- A buy reserves limit times quantity. Each fill refunds the difference to the trade price.
- An order that meets the same account's resting order is cancelled with `SelfTrade`.
- After 64 fills the remainder is cancelled with `FillLimit`, even if it would no longer cross.
- Closing an account cancels its orders in slot order, then retires its balance.
- Reset clears the book, accounts and totals. Old order IDs stay invalid.
