# Decisions

One entry per decision, newest last. "Measured" means a compiler or a test run reported it. "Calculated" means arithmetic from the code. Commit names belong to the private history from before publication.

## D01 16-byte orders linked by 16-bit slots

**Choice:** All orders live in one fixed array of 4,096. Links between them are 16-bit slot numbers, and 0xFFFF means none.
**Alternatives:** Pointers, or `std::list` with heap nodes.
**Why:** An order is 16 bytes on the PC and on the chip (measured). With pointers it would be 20 bytes on the chip, 16 KB more for the pool, and 32 bytes on the PC (calculated). A fixed array cannot run out of heap.
**Cost:** The pool size is fixed at build time. A slot number is easier to misuse than a pointer, because the compiler cannot tell it from any other small integer.
**Revisit when:** Free internal RAM on the chip turns out too small, or 4,096 orders are not enough. A bigger pool also needs a new ID layout, because the slot has 12 bits in D02.

## D02 Order ID is a generation plus a slot

**Choice:** 20 bits of generation and 12 bits of slot. The generation goes up when a slot is taken. Freed slots are reused last in, first out. Reset hands out slots from 0 again but keeps the generations.
**Alternatives:** A running 64-bit counter with a hash map from ID to slot.
**Why:** Cancel finds the order in one array access and spots old IDs. Raising the generation on take, not on free, means Reset needs no special case.
**Cost:** After 1,048,575 reuses of one slot an old ID becomes valid again (calculated). Last in, first out makes one busy slot reach that sooner. IDs are also guessable, so the owner check matters.
**Revisit when:** Clients keep IDs across long sessions.

## D03 One Command in, a bounded list of Events out

**Choice:** `apply()` runs one command to the end and returns at most 66 events: Accepted, 64 fills, one Cancelled. The fill cap wins over every other reason to stop.
**Alternatives:** Callbacks per event, or an unbounded list.
**Why:** The buffer is fixed at 1,320 bytes (measured). The firmware can check for output space before it takes a command. Tests compare plain lists.
**Cost:** An order that meets more than 64 resting orders loses its remainder and must be sent again. The caller must copy the events before the next call.
**Revisit when:** `FillLimit` cancels show up often in real trading.

## D04 Rejected events are minimal

**Choice:** Rejected carries the reason, the account and the command's order ID. Accepted carries the full order with the limit in force. Unused fields are zero.
**Alternatives:** Echo the whole command in every reject.
**Why:** The sender already has the command. A market order that was rejected has no meaningful price to report.
**Cost:** The sender must match rejects to commands by order of arrival.
**Revisit when:** The protocol in step 3 needs more to match a reply to its command.

## D05 Every order takes a slot before matching

**Choice:** IOC and market orders take a pool slot too, and give it back at the end of the command.
**Alternatives:** Take a slot only when an order rests.
**Why:** Every trade can name both orders by ID, and there is one path for all order types.
**Cost:** A full pool rejects an order that would have filled at once, even though that order would have freed slots. Only cancels and closed accounts then make room.
**Revisit when:** `BookFull` happens in real use.

## D06 At most 32 open orders per account

**Choice:** The cap is checked before matching and applies to every order type.
**Alternatives:** No cap, or a cap on resting orders only.
**Why:** One visitor can hold at most 32 of the 4,096 slots. Closing an account produces at most 33 events, which fits the buffer from D03.
**Cost:** An account at the cap cannot send even an IOC until it cancels something. 128 accounts at the cap still fill the pool (calculated).
**Revisit when:** The market maker bot needs more than 32 quotes.

## D07 Close an account by scanning the pool

**Choice:** Walk the slots in order, cancel that account's orders, stop when its open order count is 0.
**Alternatives:** A linked list of orders per account.
**Why:** The list would add two 2-byte links to each order, 16 KB in total (calculated). The list head would fit in the padding of an account (measured). Closing is rare. The slot order also makes the event order predictable.
**Cost:** The worst case visits all 4,096 slots. The slowest one seen took 32,825 cycles, or 137 microseconds, on the chip (measured, RAM build). It stopped at slot 4,074 with 27 orders, so a full scan with 32 orders would take a little longer. That is more than twice the slowest order.
**Revisit when:** The chip's latency numbers show that closing an account delays orders.

## D08 Reserve funds when an order is accepted

**Choice:** Keep available and reserved amounts per account and move money between them. Check everything that can fail before the first change.
**Alternatives:** Check funds at the moment of the trade.
**Why:** A resting order can always pay, so matching never fails halfway and nothing has to be undone.
**Cost:** Money behind a resting order cannot be used elsewhere, even if that order never fills.
**Revisit when:** Not expected.

## D09 64-bit cash, 32-bit shares

**Choice:** Available cash is 64-bit. Reserved cash and shares are 32-bit.
**Alternatives:** 32-bit everywhere.
**Why:** Every new account adds 100,000 cash, and trades can gather it in one account. 32 bits would overflow after 21,474 accounts. Shares would take 10.7 million accounts. An account cannot reserve more than 32 orders times 1,023,000 (all calculated).
**Cost:** 4 KB more RAM for 1,024 accounts (calculated). The share limit is real, but nothing guards against it.
**Revisit when:** A season could open millions of accounts without a Reset.

## D10 An array of prices plus a two-level bitmap

**Choice:** Each side has one level per price, 0 to 1023. A bitmap of 32 words marks levels in use, and one summary word marks words in use.
**Alternatives:** `std::map`, or a sorted list of levels.
**Why:** Any level is one array access. The best price takes two word reads however empty the book is. Nothing is allocated.
**Cost:** 16,648 bytes even for an empty book (calculated). It only works because the price range is small.
**Revisit when:** The price range grows a lot.

## D11 Compare with a reference engine instead of many tests

**Choice:** 18 short unit tests with values worked out by hand, plus one random run against a slow engine built on standard containers. The run fails unless every reject and cancel reason occurs.
**Alternatives:** A large unit test suite with a framework.
**Why:** Random commands reach combinations nobody would write down. The reference stores what an account owns and adds up its reserved part from its orders, so it cannot repeat a mistake in the engine's running balances.
**Cost:** The same author wrote both engines, so a rule misread the same way twice passes. The first failure stops the run, and it is not shrunk to a small example.
**Revisit when:** A bug gets past both.

## D12 Own random generator and a field-by-field hash

**Choice:** SplitMix64 for random numbers, one draw per statement, and 64-bit FNV-1a over each event field in a fixed byte order.
**Alternatives:** `std::uniform_int_distribution`, and hashing the bytes of the struct.
**Why:** The standard leaves the distribution's algorithm and the order of draws inside one expression to the compiler. Struct bytes include padding. Either could make the PC and chip hashes differ when the engine is right.
**Cost:** A new Event field must be added to the hash by hand. The hash only repeats on a newly constructed exchange, because generations survive a Reset. The PC and the chip give the same hash for 1,000,000 commands (measured, see RESULTS.md).
**Revisit when:** The Event struct changes.

## D13 Static storage, cleared in place

**Choice:** The exchange is one object in static storage. Reset fills its arrays in place.
**Alternatives:** Assign a fresh object on Reset.
**Why:** A fresh book could be built on the stack first, and chip tasks have small stacks. The largest single stack frame in the engine is 96 bytes with the `-O3` the firmware uses (measured with `-fstack-usage`). The whole replay used 2,740 bytes of the task's stack (measured).
**Cost:** `clear()` must list every member, so a new member has to be added there.
**Revisit when:** Not expected.

## D14 Dropped: sim/, PSRAM and bench/ (the simulated chip came back, see D35)

**Choice:** No separate chip simulator, no use of the PSRAM, no benchmark directory.
**Alternatives:** Build all three, as the first plan said.
**Why:** The spec wants `sim/` only for when no board is available, and there is a real board. PSRAM was only for history and logs, which this version does not keep. The engine's 108,128 bytes (measured) are meant for internal RAM. `tools/replay` already times the engine on the PC, and the chip has its own histogram (D17).
**Cost:** No program on the PC acts like the whole chip, network included. The chip keeps no trade history. `replay` gives an average, not percentiles.
**Revisit when:** The relay needs testing without the board.

## D15 A C++20 relay instead of TypeScript

**Choice:** The relay is written in C++20. The owner confirmed it at the start of step 3.
**Alternatives:** TypeScript on Node, as the first plan said.
**Why:** The relay and the chip can share one copy of the protocol code, so the two sides cannot drift apart.
**Cost:** Web server work takes more code in C++, and memory mistakes become possible in a program that faces the internet.
**Revisit when:** The relay needs features that only the web world has ready made.

## D16 One golden hash in a shared header

**Choice:** `golden.hpp` holds the command count and the expected event hash. The PC test and the firmware both check against it.
**Alternatives:** A copy of the number in each program, or comparing two printed hashes by eye.
**Why:** The PC and the chip cannot disagree about what is right, and a change in behaviour fails the PC test before anyone loads the chip.
**Cost:** A wanted change to a rule, the generator or the hash means updating the constant by hand.
**Revisit when:** Not expected.

## D17 A fixed histogram, not a list of samples

**Choice:** Values below 32 are exact. Above that every power of two has 16 buckets. 464 counters, 1,864 bytes, integers only.
**Alternatives:** Store every sample and sort, or keep only an average.
**Why:** A million samples need 4 MB, and the chip has 512 KB of internal RAM. An average hides the slow commands, which are the interesting ones. The exact maximum is kept separately.
**Cost:** Percentiles can be up to 1/16 too high, never too low. A test compares them with a sorted list. A change smaller than a bucket is invisible except in the maximum.
**Revisit when:** A decision depends on a difference below 6%.

## D18 Time apply() with the cycle counter, interrupts on

**Choice:** Read the CPU cycle counter just before and after `apply()`. Five rows: all but Reset, the same without CloseAccount, commands that traded, CloseAccount, Reset.
**Alternatives:** `esp_timer`, which counts microseconds. Turning interrupts off around the call.
**Why:** The median command takes about one microsecond, and about half of the generated commands are rejects, so a microsecond clock cannot see it. A read costs 1 cycle (measured). Interrupts happen in real use, so the numbers include them. CloseAccount and Reset have their own rows because their bounded but large work would hide the orders.
**Cost:** A sample can include an interrupt. In a temporary build with interrupts off the slowest order took 21,841 cycles instead of 22,893, so an interrupt, probably the timer tick, can add about 1,000. RESULTS.md shows how this confuses comparisons between builds. The cycle counter wraps after 17.9 s (calculated), far longer than any command.
**Revisit when:** Wi-Fi runs in step 3 and interrupts become frequent.

## D19 Engine code in internal RAM

**Choice:** A linker fragment puts `exchange.cpp` and its constants in internal RAM in the flash build. The timing function is there too. The generator and the hash stay in flash.
**Alternatives:** Run everything from flash through the cache.
**Why:** Code in flash must be fetched over a 40 MHz bus when it is not in the cache, and in step 3 the Wi-Fi and TLS code will compete for that cache. In RAM the time of a command does not depend on what ran before it.
**Cost:** 4,552 bytes of internal RAM (measured from the linker map), 3,532 before D23. The gain over running from flash is not measured. With this placement the flash build is as fast as a build that runs entirely from RAM (measured, see RESULTS.md).
**Revisit when:** Internal RAM runs out.

## D20 A RAM-only build for measuring (replaced by D25)

**Choice:** `sdkconfig.ram` adds two settings that link the whole program into RAM and leave out the flash driver. `run_in_ram.py` loads it over USB, prints the report and resets the board.
**Alternatives:** Write flash for every run.
**Why:** The board keeps its saved firmware, and this program has no code that could write flash. One source and one set of defaults serve both builds.
**Cost:** It says nothing about flash cache effects. It is gone after a reset. It only fits while the program is small, so it will not hold Wi-Fi.
**Revisit when:** The firmware no longer fits in RAM.

## D21 The flash fix travels with this repo

**Choice:** `firmware/bootloader_components/xm25qh128a_compat` is a copy of the fix from the board's diagnostics project, with a script that checks the built bootloader. Flash runs in DIO mode at 40 MHz.
**Alternatives:** Rely on a patched ESP-IDF on one PC.
**Why:** The board's XMC XM25QH128A flash (ID 20 70 18) is missing from ESP-IDF's list, so the stock bootloader restarts forever. Stock code also writes the flash status register on every boot, because this chip answers a register read in an unexpected way. Anyone who clones this repo gets the fix.
**Cost:** 45 lines that hook into ESP-IDF's internals. Other flash chips take the stock path.
**Revisit when:** ESP-IDF changes version, or supports this chip.

## D22 Pause between batches (benchmark only, the exchange sleeps when it has nothing to do)

**Choice:** The engine task sleeps for one tick after every 10,000 commands, outside the timed part. The watchdog stays on for the idle task of both cores and stops the program if one starves.
**Alternatives:** Turn the watchdog off, or call `taskYIELD()`.
**Why:** `taskYIELD()` only gives way to tasks of the same or higher priority, so the idle task would never run. The watchdog will matter once the chip runs unattended.
**Cost:** The run takes up to 1 s longer (calculated from 100 pauses of at most 10 ms).
**Revisit when:** The engine waits for real commands in step 3 and sleeps by itself.

## D23 What the latency pass kept

**Choice:** `-O3` for the engine only, counters in front of the big arrays, the best price read again only when a level runs empty, a short path for a filled order that leaves the front of its queue, and a closing scan that tests the account first in a bottom-tested loop.
**Alternatives:** The simpler code before it, and the ideas under "Rejected" below.
**Why:** The slowest order fell from 21,836 to 13,407 cycles with interrupts masked, and p99.9 of orders and cancels from 11,263 to 6,655 with them on. The slowest CloseAccount fell from 68,711 to 32,825 (all measured, RAM build). After `-O3` a fill is limited by its number of instructions, so the gains came from doing less work per fill.
**Cost:** 1,020 bytes more internal RAM. `trade()` now has its own short copy of the unlink logic in `remove_from_book()`, and both must stay correct. The random comparison with the reference engine covers both.
**Revisit when:** The flash build is measured, or orders need to be faster than 64 fills in 60 microseconds.

Rejected:

- Forcing the hot functions inline on top of `-O3`: p99 fell 5%, CloseAccount got 8% slower, and it needs a macro because MSVC lacks the attribute.
- `[[unlikely]]` on the reject path: p99 rose from 1,087 to 1,151. Rejects are 48% of the test commands, so the hint is also wrong for this workload.
- `-falign-loops`: the chip stops in the constructor. The disassembly shows zero bytes in front of loops, in the path that gets executed, and zero is an illegal instruction on this CPU. That this is what stops the chip is inferred from there and from where the output ends.
- Building events in place: `-O2` already did it in `trade()`, seen in the disassembly.
- Reordering `Order` and `Account`: not tried. Once the address of an order is known, every field is one instruction away, and internal RAM has no cache lines to align to.
- Turning interrupts off around `apply()`: used once as a diagnostic, never in a result. Real use has interrupts.

Not testable in the RAM build: the engine in RAM against flash (D19). By configuration, core 1 runs only the engine and FreeRTOS's own tasks and tick, so there was nothing to move. Step 3 has to keep Wi-Fi on core 0.

## D24 The system design is one interactive web page (look and contents extended by D29)

**Choice:** `docs/system-design.html`, one file with no build step. It runs in a browser and nothing is served from the chip. Parts that are not built yet are drawn dashed and labelled as planned.
**Alternatives:** A static diagram. The real engine compiled to WebAssembly. A page served by the ESP32.
**Why:** A reader can place an order and see the slots, queues and bitmap change. WebAssembly needs another toolchain, and the real engine does not report its inner steps. Serving it from the chip would use memory that Wi-Fi and TLS need.
**Cost:** The page holds a second, simplified copy of the matching rules and a copy of the numbers in RESULTS.md. A change to either must be made twice. Its copy was checked with 4,000 random orders at each of two screen widths: totals stayed constant and the book never crossed. It is not compared with the C++ engine.
**Revisit when:** A matching rule changes, or step 3 turns dashed boxes into real ones.

## D25 One firmware, run from flash

**Choice:** Drop the RAM-only build from D20 and an engine-only option. There is one firmware, and it always has the network on.
**Alternatives:** Keep a build without the network to compare against.
**Why:** The board's old firmware may now be replaced, and Wi-Fi does not fit in a RAM-only program. The latency with the network on equals the earlier numbers without it (measured), so a second build would show nothing new.
**Cost:** To measure the engine alone again, check out commit 1027453.
**Revisit when:** The latency gets worse and the cause could be the network.

## D26 Everything but the engine on core 0

**Choice:** Wi-Fi, TCP/IP, TLS and the WebSocket are pinned to core 0. Wi-Fi power saving is off. TLS and TCP buffers keep the ESP-IDF default sizes. A send may take 10 s.
**Alternatives:** Let ESP-IDF pick a core for the TCP/IP task, which is its default. Smaller buffers.
**Why:** Work on the engine's core would delay orders. Power saving delays incoming messages. The defaults leave 94,896 bytes free at the lowest point (measured), so there is no reason to tune them. One lost packet can take TCP seconds to repair, and the client closes the connection when a send times out.
**Cost:** Wi-Fi, TLS and two task stacks take up to 112,976 bytes (measured), more than the exchange. The radio stays on, so the chip runs warmer. A dead connection may take 10 s to notice.
**Revisit when:** The two queues of step 3 need more memory than is left.

## D27 This PC's hotspot for 2.4 GHz

**Choice:** Connect the board through the Windows hotspot on 2.4 GHz.
**Alternatives:** Turn on 2.4 GHz in the router.
**Why:** The ESP32-S3 has no 5 GHz radio, and the router only offers 5 GHz. The hotspot needs no router login and changes nothing for others at home. The relay of step 3 will run on the same PC.
**Cost:** It works only while the PC is on and online. The PC's one radio serves two bands, so the delay jumps between 2 and 289 ms (measured). Windows turns an idle hotspot off.
**Revisit when:** The exchange goes online in step 5. It then needs a 2.4 GHz network that is always on.

## D28 Wi-Fi details live in the board's settings partition

**Choice:** `provision_wifi.py` writes the name and password to the NVS partition once, from stdin.
**Alternatives:** Compile them in from an ignored header file.
**Why:** They never enter the source, the firmware image, the command line or Git. A firmware update keeps them.
**Cost:** One extra step for a new board. They are stored unencrypted, so whoever holds the board can read them. Encrypting them needs eFuses, which cannot be undone.
**Revisit when:** The board leaves the owner's hands.

## D29 The design page is a set of working models (look replaced by D30)

**Choice:** The page shows the system as science exhibits. Orders are balls that roll through a model of the board. The visitor can flood it, slow the network, cut the Wi-Fi or restart the chip. A full system diagram, the opened board, two hand-worked parts and the engine sandbox follow. Built parts are painted, planned parts are bare and dashed. Buy is green and sell is red, as planned for the board's light.
**Alternatives:** Keep the first version, a plain diagram with a step list. A recorded video. An animation library or a 3D scene.
**Why:** A queue that fills up, or an engine that waits for room, is easier to see than to read. The model follows the planned rules: one command at a time, room for the results before a command is taken, refusal when full. Plain SVG and browser animation need no library and no build step.
**Cost:** The file is about twice the size of the first version (68 KB against 35 KB, measured). The model uses queues of 8 and room for 3 results where the chip will use other sizes, and it runs about a million times slower than the real engine. It is not connected to the board. The page now holds a third description of the queue rules, after the spec and the future firmware. The one fixed colour palette ignores the viewer's dark mode.
**Revisit when:** Step 3 builds the queues and the relay. Their boxes, pipes and sizes on the page must then change from planned to built.

## D30 The design page looks like the portfolio

**Choice:** Colours, Geist type, panels, pill buttons, small monospace section labels and the floating dock follow drunktrader.dev, in its dark and light themes. Solid means built and dashed means planned. Blue is core 0, violet is core 1, green is buy, red is sell. A dot picture of the board sends out one ripple for each order the model finishes.
**Alternatives:** Keep the painted science-exhibit look of D29.
**Why:** The owner asked for it. The page will be shown next to the portfolio, so the two should look like one person's work. The models, facts and tests of D29 did not change.
**Cost:** The page copies the portfolio's colour values, so a change there must be repeated here. Geist loads from Google Fonts, and without a connection the system font takes over. Quiet panels stand out less than the painted walls did.
**Added later:** A button in the header switches between light and dark. Before that only the system setting did, so the light theme was easy to miss. The choice is stored in the browser.
**Revisit when:** The portfolio changes its look, or the trading page of step 4 needs the same styles. They should then move into one shared stylesheet.

## D31 A sequence number is a place in a queue

**Choice:** Commands and events are numbered by their position in the chip's two queues. Both sides open a connection with "the next number I expect". The chip keeps an event until the relay confirms it, and the relay keeps a command until it is answered.
**Alternatives:** The first plan: after a reconnect the chip sends a full snapshot of the book, and the relay throws its copy away.
**Why:** A snapshot restores the state, but the trades that happened during the break are gone. With numbers, a break is invisible except for the delay. It also needs no snapshot message and no second way to build the relay's copy. The chip took 60,000 random commands while the Wi-Fi was cut twice, and every event arrived once and in order (measured).
**Cost:** The event queue is also the resend buffer, 512 entries of 28 bytes. When the relay stays away and the queue fills up, the engine stops taking commands.
**Revisit when:** The queue peaks in the chip's report stay at 512.

## D32 The relay never sends more than the chip can hold

**Choice:** At most 256 commands may be unanswered. Past that the relay itself answers "busy". The chip's queue holds 512, because a restarted relay does not know what the old one left there. It adds one Reset and waits for the answer. The chip gives a queue slot back before it queues the events, so an answer always means there is room.
**Alternatives:** The first plan: the chip refuses with a BUSY message.
**Why:** The queue cannot overflow, so the chip needs no code and no message for it. A refusal costs no trip over Wi-Fi.
**Cost:** 4 KB for the second half of the queue. On a slow connection 256 commands per round trip limit the throughput. Over the hotspot that gave 1,076 commands a second (measured). The first version had a queue of 256, and a review showed that a relay restart at a bad moment could then lock the chip out for good.
**Revisit when:** The limit for all visitors has to rise above that.

## D33 The relay builds its copy of the book from events

**Choice:** The chip sends only events. The relay adds them up to price levels, balances and open orders.
**Alternatives:** The first plan: the chip also sends changed balances and price levels.
**Why:** The relay needs every order anyway, to show visitors their own. The chip would need more messages, more memory and a rule for when to send them.
**Cost:** The relay repeats the money rules of the engine, about 40 lines. `protocol_test` compares both copies in full every 1,000 steps of a random run, with cut connections and restarts of either side.
**Revisit when:** A rule in the engine changes. The test then fails until the copy follows.

## D34 One list of fields per message

**Choice:** `messages.hpp` names the fields of each message once. The size, the encoder and the decoder come from that list. The decoder checks the length, every enum value and every flag.
**Alternatives:** Separate encode and decode functions. Casting bytes to structs. A generator such as Protocol Buffers.
**Why:** Encoder and decoder cannot disagree. Casting depends on padding and byte order. A generator is one more tool on both sides for six small messages.
**Cost:** It uses templates, which take a moment to read. A wrong enum value closes the connection instead of being answered.
**Revisit when:** Old and new versions must work together. Today a different version is refused.

## D35 A simulated chip and a load test inside the relay

**Choice:** `relay --sim` runs the chip's own session code and engine in the same program. `relay --load N` sends N random commands to the real chip and compares every event with a second engine.
**Alternatives:** A separate `sim/` program, as the first plan said. A load test made of many browsers.
**Why:** The session code has no platform parts, so the simulation is 20 lines and cannot drift from the firmware. The engine is deterministic, so the PC knows every answer in advance.
**Cost:** The simulation skips Wi-Fi, TLS and the two cores, so it proves nothing about those. The load test needs a freshly started board.
**Revisit when:** Not expected.

## D36 uWebSockets on one thread

**Choice:** uWebSockets 20.74 with its own TLS, nlohmann/json for browser messages, versions pinned in `vcpkg.json`. One thread runs everything.
**Alternatives:** Boost.Beast. Several threads. Writing WebSocket code by hand.
**Why:** It has what this needs built in: one message to all browsers, a limit on unsent data for each browser, pings. One thread needs no locks, and the chip is slower than one PC core anyway.
**Cost:** One slow handler delays everybody, so nothing in it may wait. The compression support is switched off. OpenSSL takes most of the first build's 14 minutes (measured).
**Revisit when:** One thread is too slow for the visitors.

## D37 The chip trusts one certificate and has its own port

**Choice:** The chip connects straight to the relay on port 8443. The relay makes its own certificate, and the chip accepts only that one. Browsers use port 8080, reachable only from the same machine, behind a proxy that adds HTTPS.
**Alternatives:** One public port and a certificate from a public authority for both.
**Why:** It works the same on a home network and in the cloud. No public authority has to be trusted, and a certificate that renews by itself cannot lock the chip out. Anyone who reaches the chip's port still needs the token.
**Cost:** A new certificate means a visit to the board with a USB cable. The firewall needs one more open port.
**Revisit when:** The certificate or its key leaks.

## D38 Send at once instead of collecting (TCP_NODELAY)

**Choice:** Switch off TCP's habit of holding back small packets on the chip. The firmware builds the connection's transport itself to get at the socket.
**Alternatives:** Leave the default.
**Why:** The WebSocket client writes the header and the body of a message separately, and TCP held the body back until the header was confirmed. Half of the round trips took up to 168 ms with the default and 66 ms without it (measured, two runs of 100 each).
**Cost:** Slightly more packets. By building the transport itself the firmware must also switch on `propagate_control_frames`. Without it the client never sees the relay's answers to its pings and hangs up every 10 seconds, which happened.
**Revisit when:** The client library offers the setting itself.

## D39 Three bots with simple rules

**Choice:** One market maker quotes five prices on each side. Its middle price depends only on how many shares it holds. Two traders send small random market orders.
**Alternatives:** A price that follows a random walk or real market data.
**Why:** Buying from the maker raises its price and selling lowers it, so the market reacts to visitors and is pulled back by itself. The rule needs no memory, so it also works after a restart.
**Added later:** When the maker runs low it spreads its last shares over all five prices. Before, it put 10 on one price and left the rest of the ladder empty.
**Cost:** A patient visitor can work out the rule and profit from it. It is fake money.
**Revisit when:** The market looks boring on the trading page.

## D40 500 visitor accounts with 8 waiting orders each

**Choice:** The relay gives out 500 accounts and lets each have 8 limit orders in the book. Each address gets 10 pages and 10 remembered visitors, and for IPv6 only the first half of the address counts.
**Alternatives:** All 1,021 free accounts with the engine's limit of 32 orders. All accounts with 3 orders. A limit on the whole book.
**Why:** With 32 orders each, 140 visitors from 7 addresses filled all 4,096 order slots within the rate limits, and nobody else could trade (shown by a review). 500 times 8 is 4,000, so it cannot happen. Eight orders are enough to trade with, three are not.
**Cost:** The chip has 1,024 accounts and half of them are never used. Somebody with 50 IPv4 addresses can still take every account for 30 minutes, and then others can only watch.
**Revisit when:** More than 500 people want to trade at once, or somebody takes the accounts.

## D41 The page is plain JavaScript

**Choice:** `web/` holds HTML, CSS and JavaScript that the browser runs as they are. Types are written as comments.
**Alternatives:** TypeScript, as the first plan said. A framework.
**Why:** No build step, no packages and nothing to keep up to date. The whole page is about 800 lines. The owner agreed to it.
**Cost:** No compiler checks the type comments unless an editor does. Mistakes show up in `page_test.mjs` or not at all.
**Revisit when:** The page grows several times larger.

## D42 A ladder of prices, not a dashboard

**Choice:** The page is built around one ladder: offers above, bids below, your own orders marked on it. Tapping a price puts it into the order form. On a phone the price, four levels a side and the whole form fit on the first screen. Words come first: "Now" and "My price", not "market" and "limit".
**Alternatives:** Equal tiles for book, trades, chart and form. A chart first. Tabs on phones.
**Why:** Most visitors have never traded. The ladder shows what "buy now at 101" means, and the form is always next to it.
**Cost:** IOC orders exist in the protocol but not on the page. A phone hides levels beyond the fourth. The price line shows trades in a row, not time, because trades carry no time.
**Revisit when:** Visitors ask for more, or the phone test shows that people get lost.

**Added later:** In a computer window from 1,152 by 544 pixels nothing scrolls. Four columns share the height, the rungs stretch or shrink, and the two lists show as many whole rows as fit. More waiting orders than fit scroll inside their own list. Smaller windows and phones scroll as before. The owner asked for it.

## D43 The picture of the board shows real trades

**Choice:** The dot picture from the design page sends out one ripple for each trade that arrives, green or red like the board's light, and its lamp lights too.
**Alternatives:** Animate it all the time. Leave it still.
**Why:** It is the only motion on the page, and it means something: the chip has just decided this.
**Cost:** The drawing code exists twice, here and in the design page, which must stay a single file. So do the colour values.
**Revisit when:** The design page no longer has to be one file.

## D44 The relay serves a fixed list of files from memory

**Choice:** The relay reads seven files at the start and serves only those. The trading page may load nothing from other servers, and no inline code runs on it. The fonts are our own copies.
**Alternatives:** A general file server. A separate web server. Google Fonts.
**Why:** With no path from a request to the disk, there is no way to ask for `secrets/`. Visitors' addresses do not go to Google. One program to start.
**Cost:** A changed file needs a restart of the relay. The design page still uses inline code and Google Fonts, so it has a weaker policy.
**Revisit when:** The proxy of step 5 could serve the files better.

## D45 Phones at home are let in by address, and nobody is believed

**Choice:** `--lan ADDRESS` opens the browser port on one address of the PC. The relay believes `X-Forwarded-For` only from its own machine. Admin commands work only from its own machine and not through a proxy.
**Alternatives:** Listen on all addresses. Always believe the header.
**Why:** A phone could otherwise invent a new address for every message and get around all limits. Listening everywhere would include VPN networks.
**Cost:** The proxy of step 5 must replace the header and not add a second one, because the relay reads only the first. The address has to be typed, and it can change when the router hands out new ones. Traffic at home is not encrypted, so somebody in the same Wi-Fi could read a visitor's token.
**Revisit when:** Step 5 puts HTTPS in front.

## D46 The page never resends an order

**Choice:** If the connection breaks before the answer, the page says so and asks the visitor to look at their balance and orders. It reconnects by itself, but it sends nothing again. It also stays away after "opened in another tab".
**Alternatives:** Resend with the same number and let the relay sort it out.
**Why:** The relay and chip already make sure that what the relay took runs exactly once. Only the last stretch to the phone is open, and a second order would cost the visitor money.
**Cost:** The visitor has to look for themselves.
**Revisit when:** The relay remembers request numbers across connections.

## D47 The board comes in through the proxy on port 443

**Choice:** On the server, Caddy passes `/chip` on to the relay's own port. For the name `exchange-relay` it shows the relay's own certificate, so the board still trusts exactly that one. Both relay ports listen only on the server itself. The port is a setting on the board.
**Alternatives:** Open port 8443 to the internet, as D37 planned. Let the board trust public certificates.
**Why:** The server's cloud firewall lets in only 22, 80 and 443, and other networks often block unusual ports too. Pinning stays, and one port less faces the internet.
**Cost:** Caddy holds a copy of the relay's key and sees the board's messages, on the same machine. One more step for each message.
**Revisit when:** The relay moves to a server without a proxy.

## D48 The relay in a container with the host's network

**Choice:** `compose.yaml` runs the relay as an ordinary user, with a read-only disk, no privileges and 256 MB of memory at most. It shares the server's network.
**Alternatives:** A separate container network. A systemd service.
**Why:** The relay believes only 127.0.0.1 about who a visitor is, and in a separate network everybody would look like Docker. The container keeps it apart from the other projects on the same server.
**Cost:** Its ports must be free on the server. The first build compiles OpenSSL.
**Revisit when:** The server runs nothing else.

## D49 The page on GitHub Pages, the relay on the server

**Choice:** GitHub Pages serves the trading page and the design page. A workflow writes the relay's name into the page. The relay serves the same files at its own address.
**Alternatives:** Only one of the two.
**Why:** The page opens even when the server is down, and can then say so. The same files work in both places because every path in them is relative.
**Added later:** The relay's own address, https://exchange.drunktrader.dev, is the one we give out. The copy on GitHub Pages is the spare.
**Cost:** Two addresses, and a visitor is a different person on each, because the browser keeps their token for each address. GitHub Pages cannot forbid other sites to show the page in a frame.
**Revisit when:** The project gets a domain of its own.

## D50 The star button asks GitHub itself

**Choice:** The header of both pages links to the repository. The visitor's browser asks GitHub for the number of stars, at most once an hour. While there are none, the button says "Star".
**Alternatives:** Let the relay ask and pass the number on. A ready-made badge from another service.
**Why:** Few lines, and nothing new in the relay. A badge service would be one more party that sees visitors.
**Cost:** GitHub sees the address of everybody who opens the page. GitHub answers only 60 such questions an hour for one address, so in a big office the number can be missing.
**Revisit when:** Visitors should not be visible to GitHub.
