# Results

Every number here comes from a run on the ESP32-S3 board, unless it says PC. "Not measured" means exactly that. The newest results come first, then the engine on its own. Commit names like `bdee034` belong to the private history from before this repository was published. They only show which results share a version.

## On the public internet, step 5

The relay runs in its container on an arm64 server with two cores, behind Caddy. The board is at home behind the PC's hotspot. Headless Chrome on the same PC opens the page on GitHub Pages.

- From the tap to the answer, 15 orders: 94 to 323 ms, half within 129 ms. That is two trips to the server and back, and the hotspot described below.
- `page_test.mjs` passed on the public page, with two visitors trading through the board. Its admin part was left out, because admin commands work only on the server.
- The relay used 2.5 MB of memory and under 0.1% of a core with the bots and two visitors.
- On Linux `engine_test` and `protocol_test` passed with address and undefined behaviour checks (GCC 13).
- Many visitors at once, and an hour under load: not measured.

## The trading page, step 4

`tests/page_test.mjs` drives two separate browsers of 390 by 780 pixels (headless Chrome on the PC) against the relay and the real board, firmware bdee034.

- They traded with each other through the chip. The page showed 40, 62 and 81 ms from tap to answer in three runs, over the same hotspot as below.
- Reload, cancel, refusals, a second tab, pause and a new season passed on the board and with `--sim`.
- Board restarted with the page open: "Chip offline" after 7 s, live again after 31 s with a new season.
- Orders sent by `relay_test.mjs` on the PC: half answered within 65.8 ms, 95% within 78.9 ms, slowest 84.5 ms (40 orders).
- Fits without sideways scrolling at 320, 360, 390, 900 and 1,440 pixels.
- The relay ran under AddressSanitizer with `relay_test.mjs` without a finding.
- Two real phones: not tested yet. A real iPhone and a screen reader: not tested.

## The whole system, step 3

Commit bdee034, or 656d6be where a row says so. The relay runs on the PC, the board reaches it through the PC's 2.4 GHz hotspot, over TLS. Firmware settings from `sdkconfig.defaults`.

### Correct under load

`relay --load` sends random commands (`CommandGenerator`, seed 1) through the real chip as fast as the connection takes them. A second engine on the PC predicts every event.

| Run | Commands | Events | Result | Commands a second |
|---|---|---|---|---|
| Steady connection | 100,000 | 140,123 | all as predicted | 1,076 |
| Steady connection, 656d6be | 100,000 | 140,123 | all as predicted | 962 |
| Hotspot switched off twice for 5 s in the middle, 656d6be | 60,000 | 83,955 | all as predicted, none lost, none twice | 476, breaks included |

- The rate is the limit of this connection with 256 commands on the way, not of the engine. The most the chip can take is not measured.
- The event queue reached 511 of 512 places, so the engine did have to wait for room. At most 206 commands waited.
- Lowest free internal RAM under load: 58,812 bytes, or 61,096 at 656d6be, whose command queue was half as long. With ordinary traffic: 70,636 bytes. After 80 minutes with tests, reconnects and visitors: 49,896 bytes.
- Time inside `apply()` in both steady runs: p50 862 ns, p99 5,329 ns, p99.9 115,195 ns, max 132,425 and 139,716 ns. This includes CloseAccount and leaves out Reset. The first two are the same as without a network.
- The chip reached 48.7 C under load and 42.7 to 44.7 C otherwise.

### Browser to chip and back

A Node program on the PC plays the browser. Time from sending an order to receiving its result.

| Chip's TCP setting | Orders | Half within | 95% within | Slowest |
|---|---|---|---|---|
| TCP_NODELAY, 656d6be, run 1 | 100 | 65.6 ms | 154.4 ms | 162.8 ms |
| TCP_NODELAY, 656d6be, run 2 | 100 | 66.5 ms | 151.5 ms | 259.5 ms |
| TCP_NODELAY, bdee034 | 100 | 70.2 ms | 176.1 ms | 366.6 ms |
| default, 656d6be, run 1 | 100 | 168.2 ms | 179.7 ms | 271.9 ms |
| default, 656d6be, run 2 | 100 | 168.1 ms | 178.3 ms | 373.8 ms |
| no chip, `relay --sim`, bdee034 | 20 | 0.4 ms | 0.6 ms | 0.8 ms |

A plain ping to the board, at 656d6be, took 1 to 79 ms, 28 ms on average, climbing and falling in a saw-tooth. The PC's one radio serves the 5 GHz router and the 2.4 GHz hotspot in turn (inferred). So these times describe this test network. From a phone, or through a normal router: not measured.

### Recovery

| What happened | What a visitor saw |
|---|---|
| Board restarted | orders refused as "chip is offline", 1 to 6 s later a new season with a fresh account, crash counter up by one |
| Hotspot off for 5 s | the same refusal, back after 24 to 33 s, the resting order and all money still there |
| Relay killed under full load, then restarted three times | the chip was back after 10, 3 and 2 s, new season, all visitor tests passed. The chip's event queue had been at 510 of 512 |

- Slow starts are Wi-Fi, not the address (four starts at 656d6be). The board's first requests to join fail with reason 2, authentication expired. Probably the hotspot does not answer while the PC's radio is on the other band (inferred). Joining took 3.8 to 20.6 s in four starts, the address then about 1 s, the relay 0.5 to 3 s. One start took more than 75 s.
- Longest run without a break: 13.5 minutes at 656d6be, with only the bots trading. The one-hour run belongs to step 5.
- The benchmark build at commit b2471e6 still gives the golden hash and the latencies below.

- PC only: `protocol_test` and `relay --sim` with `relay_test.mjs` ran under AddressSanitizer without a finding.
- The board's light: built, but nobody has checked it by eye yet.

## Setup of the engine measurements

| | |
|---|---|
| Chip | ESP32-S3 revision v0.2, 240 MHz, PSRAM off |
| Code runs from | internal RAM, all of it. **These are RAM-build numbers** |
| Data lives in | internal RAM |
| Build | ESP-IDF v5.5.7 with a local flash patch, so the chip reports `v5.5.7-dirty`. The RAM build leaves the flash driver out. GCC 14.4.0, `-O2 -std=gnu++20 -fno-exceptions`, `-O3` for `exchange.cpp` since commit 5947e02, `sdkconfig.defaults` plus `sdkconfig.ram` |
| Workload | `CommandGenerator`, seed 1, 1,000,000 commands, one replay per boot |
| Timed | `apply()` only, including the call. Not the generator, not the hash |
| Interrupts and watchdog | on |

**485,436 of the 1,000,000 commands (48%) are rejects.** They are cheap and pull down every row that includes them. The "at least one trade" row has none.

p50, p99 and p99.9 come from a histogram and are at most 1/16 too high. The maximum is exact. Reading the cycle counter costs 1 cycle, which is included in every sample. ns is cycles divided by 0.24.

## Correctness

The chip's event hash is `cd891903077a6b03` in every run, the same as on the PC (`engine/include/exchange/golden.hpp`).

## Current numbers, commit e437de0

Three runs. Between them the slowest order varied from 14,302 to 14,339 cycles, and nothing else changed.

| Commands | Samples | p50 | p99 | p99.9 | max |
|---|---|---|---|---|---|
| all except Reset, cycles | 999,969 | 207 | 1,279 | 27,647 | 32,825 |
| in ns | | 862 | 5,329 | 115,195 | 136,770 |
| the same without CloseAccount, cycles | 994,166 | 207 | 1,087 | 6,655 | 14,339 |
| in ns | | 862 | 4,529 | 27,729 | 59,745 |
| at least one trade, cycles | 180,645 | 495 | 3,071 | 13,311 | 14,339 |
| in ns | | 2,062 | 12,795 | 55,462 | 59,745 |
| CloseAccount, cycles | 5,803 | 18,431 | 31,743 | 32,767 | 32,825 |
| in ns | | 76,795 | 132,262 | 136,529 | 136,770 |
| Reset, cycles | 31 | 98,303 | 98,653 | 98,653 | 98,653 |
| in ns | | 409,595 | 411,054 | 411,054 | 411,054 |

- p99.9 and max of the first row are CloseAccount commands, because those are 0.6% of the samples. That is why the second row exists.
- The slowest orders all made 64 fills (checked by replaying them on the PC). That is about 210 cycles, or 0.9 microseconds, per fill (calculated from the 13,407 below, without interrupts).
- **The maxima are the slowest commands seen, not proven worst cases.** The slowest order took its 64 fills from one price level, and no order in this workload emptied more than 14. The slowest CloseAccount cancelled 27 orders, and an account can have 32.
- The replay left 201,332 bytes of internal RAM free (minimum 196,860) and used 2,740 of the task's 8,192 bytes of stack. `sizeof(Exchange)` is 108,128. The chip was at 35.7 C.

## Before and after the latency pass

Cycles, three runs per row, orders and cancels only except in the CloseAccount column. A range means the runs differed. The last column comes from a separate diagnostic build that masks interrupts around `apply()`, one run per kept step. It shows the engine's own worst order. It is not a latency result.

| Step | p99 | p99.9 | max | CloseAccount max | max, interrupts masked | |
|---|---|---|---|---|---|---|
| Before, 1b8676b | 1,663 | 11,263 | 22,887 to 22,888 | 68,711 | 21,836 | |
| Closing tests the account first | 1,663 | 11,263 | 22,892 | 45,697 | 21,836 | kept |
| `-O3` for the engine | 1,279 | 8,703 | 17,357 to 17,663 | 45,470 | 16,715 | kept |
| Forced inlining of 12 functions | 1,215 | 8,191 | 17,818 to 17,857 | 49,199 | not measured | rejected |
| Counters before the big arrays | 1,215 | 8,191 | 17,420 | 45,139 | 16,362 | kept |
| Best price read once per level | 1,215 | 7,935 | 16,873 to 16,895 | 45,139 | 15,995 | kept |
| Filled order leaves the front directly | 1,087 | 6,655 | 13,405 | 45,139 | 13,407 | kept |
| Bottom-tested loop when closing | 1,087 | 6,655 | 14,302 to 14,339 | 32,825 | 13,407 | kept |
| `[[unlikely]]` on the reject path | 1,151 | 6,655 | 13,451 | 36,805 | not measured | rejected |
| `-falign-loops=8`, then `=4` | does not start | | | | | rejected |

**Interrupts and the maximum.** The slowest order rose from 13,405 to about 14,320 in the last kept step, although that step only touched CloseAccount. With interrupts masked it stays at 13,407 and is always the same command, number 666,101. So the engine did not get slower. In one build an interrupt lands on a 64-fill order and adds about 1,000 cycles, and in the other it does not. It is probably the timer tick, the only regular interrupt on core 1 (inferred). A change in this maximum of less than 1,000 cycles therefore proves nothing without the masked run.

**Code placement.** The branch hint changed nothing in CloseAccount, yet that row moved by 4,000 cycles, or one cycle for each of the 4,096 slots. The likely cause is where the short loop lands in memory (inferred, not proven). Expect the CloseAccount maximum to move between about 33,000 and 37,000 cycles when unrelated code changes.

## Baseline, commit 81c2543

Three runs. Only the Reset row changed between them.

| Commands | Samples | p50 | p99 | p99.9 | max |
|---|---|---|---|---|---|
| all except Reset, cycles | 999,969 | 247 | 1,983 | 53,247 | 68,712 |
| in ns | | 1,029 | 8,262 | 221,862 | 286,300 |
| the same without CloseAccount, cycles | 994,166 | 247 | 1,663 | 11,263 | 22,893 |
| in ns | | 1,029 | 6,929 | 46,929 | 95,387 |
| at least one trade, cycles | 180,645 | 639 | 5,119 | 22,527 | 22,893 |
| in ns | | 2,662 | 21,329 | 93,862 | 95,387 |
| CloseAccount, cycles | 5,803 | 34,815 | 65,535 | 68,712 | 68,712 |
| Reset, cycles | 31 | 97,716 to 98,141 | same | same | 97,716 to 98,141 |

## From flash, with the network on

Commit d3db172 and the uncommitted versions just before it, which had the same engine and network code. Seven runs. The program runs from flash, with the engine's code in internal RAM. Core 0 holds a WebSocket over TLS open to a public echo server, through this PC's 2.4 GHz hotspot, and sends 10 messages of 256 bytes a second.

| Commands, cycles | p50 | p99 | p99.9 | max, range over the runs |
|---|---|---|---|---|
| all except Reset and CloseAccount | 207 | 1,087 | 6,655 | 13,430 to 14,486 |
| CloseAccount | 18,431 | 31,743 | 32,767 | 32,825 to 33,596 |
| Reset | 97,922 to 98,303 | same as max | same as max | 97,922 to 99,873 |

The slowest order was 14,486 cycles, or 60.4 microseconds. The slowest close was 139,983 ns and the slowest reset 416,137 ns. The percentiles are the same as in the RAM build with Wi-Fi off, so the network on core 0 has no visible effect on the engine on core 1 at this traffic. Heavier traffic is not measured.

| Internal RAM | Free, bytes |
|---|---|
| At start, with the engine in place | 207,872 |
| After Wi-Fi starts | 153,840 |
| After the encrypted connection opens | 113,144 to 113,424 |
| Lowest point in any run | 94,896 |

- The largest free block after the replay was 55,296 bytes in every run.
- The hash was right in every run, and no open connection was lost.
- The chip was at 45.7 to 46.7 C, against 35.7 to 42.7 C with Wi-Fi off.
- Opening the connection took 9.6 to 49.7 s after boot. Step 3 found that joining the Wi-Fi is the slow part, see above.
- Phone to chip and back: not measured. A ping from the PC to the board took 2 to 289 ms, 49 ms on average, with none of 30 lost. That is this PC's radio serving two bands in turn (inferred), so do not use the hotspot to judge round trip time.

An earlier version gave each send 1 s and sent 50 messages a second. It lost the connection every few seconds, because the WebSocket client closes the connection when a send times out.

## On the PC

Commit e437de0, the last one that changed the engine. MSVC Release build. `engine_test 10000000` compares 10,000,000 commands from seed 1 with the reference engine: passed, 3,328,867 trades, event hash `61d56b450f7467f5`. The full state was compared every 1,000 commands.
