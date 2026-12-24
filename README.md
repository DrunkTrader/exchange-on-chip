# Exchange on chip

**A stock exchange whose matching engine runs on an ESP32-S3, a microcontroller smaller than a stick of gum.** Visitors get fake money and trade one made-up stock against each other. The chip owns the order book, the accounts and every match.

[**Trade now**](https://exchange.drunktrader.dev/) · [Watch the film](https://youtu.be/mP3Qr6y3F30) · [See how it works](https://exchange.drunktrader.dev/how-it-works) · [Read the docs](#documentation)

[![tests](https://github.com/DrunkTrader/exchange-on-chip/actions/workflows/tests.yml/badge.svg)](https://github.com/DrunkTrader/exchange-on-chip/actions/workflows/tests.yml)
[![Follow @whyyneeeraj on X](https://img.shields.io/badge/follow-%40whyyneeeraj-000000?logo=x&logoColor=white)](https://x.com/whyyneeeraj)
[![Sponsor DrunkTrader on GitHub](https://img.shields.io/badge/sponsor-DrunkTrader-ea4aaa?logo=githubsponsors&logoColor=white)](https://github.com/sponsors/DrunkTrader)

<p>
  <img src="docs/images/board.jpg" width="49%" alt="The ESP32-S3 board held in front of a laptop, its red power light on">
  <img src="docs/images/board-dark.jpg" width="49%" alt="The same board in the dark, plugged in over USB">
</p>

> Fake money. Just a demo. The page says "Chip offline" whenever the board is unplugged, because it really is this board.

## Watch the film

A coin is tossed. Before it lands, you walk through the whole exchange, down to a single tick of the chip's clock. On every floor the real code is on the back of the picture. Six and a half minutes.

<a href="https://youtu.be/mP3Qr6y3F30"><img src="https://i.ytimg.com/vi/mP3Qr6y3F30/maxresdefault.jpg" alt="Watch on YouTube: Before the Coin Lands, a stock exchange on one chip"></a>

## What it looks like

The trading page, with the real chip behind it. The picture of the board sends out a green or red ripple for each trade the chip has just made.

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/images/page-dark.png">
  <img src="docs/images/page-light.png" alt="The trading page: a ladder of prices with two own orders marked on it, an order form, the chip's own numbers and the latest trades">
</picture>

<p align="center">
  <img src="docs/images/phone-light.png" width="32%" alt="The trading page on a phone, light theme">
  &nbsp;&nbsp;
  <img src="docs/images/phone-dark.png" width="32%" alt="The trading page on a phone, dark theme">
</p>

The [design page](https://exchange.drunktrader.dev/how-it-works) is a working model. Send orders through the chip, flood it, cut its Wi-Fi, or follow a message through the full diagram.

<p>
  <img src="docs/images/model.png" width="49%" alt="The running model: orders roll as balls from the page through the relay and the two queues to the engine">
  <img src="docs/images/design.png" width="49%" alt="The system diagram: visitor, relay server, the two cores of the ESP32-S3 and the test bench on the PC">
</p>

## How it works

```mermaid
flowchart LR
    B["Browsers"] <-->|"JSON over HTTPS"| R["Relay<br/>C++20, one thread<br/>sessions, limits, bots"]
    R <-->|"numbered bytes over TLS"| C0
    subgraph chip["ESP32-S3"]
        C0["Core 0<br/>Wi-Fi, TLS, protocol"] -->|"command queue"| C1["Core 1<br/>matching engine"]
        C1 -->|"event queue"| C0
    end
```

- **The chip decides, the relay only carries messages.** The chip opens the connection itself, so the network at home needs no open port.
- **One core for the network, one for the engine.** Two lock-free queues join them. The engine never waits for Wi-Fi.
- **A cut connection loses nothing.** Every command and event is numbered by its place in a queue. After a break both sides say which number they expect next and go on from there.
- **No heap, no exceptions, no floating point** in the engine. An order is 16 bytes. The best price is found with two word reads.

## Numbers

Measured on the board. [RESULTS.md](docs/RESULTS.md) has the conditions and everything that was *not* measured.

| | |
|---|---|
| Half of all orders and cancels decided within | 0.9 µs |
| 999 of 1,000 within | 27.7 µs |
| Slowest order seen, 64 fills | 60.4 µs |
| Commands a second over Wi-Fi and TLS, every answer checked | 1,076 |
| Memory for the whole exchange, 4,096 orders and 1,024 accounts | 108,128 bytes |

These are times inside the chip. The trip over the internet comes on top: from a tap on the public page to the answer it took 94 to 323 ms, half of them within 129 ms.

**How do we know it is right?** A second, deliberately simple engine runs the same 10,000,000 random commands on a PC and must agree on every event. The chip must then reach the same hash as the PC. Under load, the PC predicts each of the chip's answers, also while the Wi-Fi is being cut.

## Try it yourself

No board needed. The relay can run the chip's own code:

```sh
git clone https://github.com/DrunkTrader/exchange-on-chip
cd exchange-on-chip
python3 tools/make_secrets.py
docker build -t exchange-relay .
docker run --rm --network host --user "$(id -u):$(id -g)" -v "$PWD/secrets:/secrets:ro" exchange-relay /secrets --sim
```

Then open http://127.0.0.1:8080. For the tests alone you need only CMake and a C++20 compiler:

```sh
cmake -S . -B build && cmake --build build --config Release && ctest --test-dir build -C Release
```

With an ESP32-S3 board (16 MB flash) and ESP-IDF v5.5, [BUILD.md](docs/BUILD.md#3-the-board) takes you from there to your own exchange.

## Documentation

| | |
|---|---|
| [ARCHITECTURE.md](docs/ARCHITECTURE.md) | the parts, the data layout, the trading rules |
| [PROTOCOL.md](docs/PROTOCOL.md) | every message, and what happens when something breaks |
| [DECISIONS.md](docs/DECISIONS.md) | each choice with its alternatives and its cost |
| [RESULTS.md](docs/RESULTS.md) | measurements, before and after each change |
| [BUILD.md](docs/BUILD.md) | build, test, flash the board |
| [DEPLOY.md](docs/DEPLOY.md) | the relay on a server, the page on GitHub Pages |

```
engine/     matching engine and accounts, no platform code
protocol/   messages, the lock-free queue, the chip's half of the conversation
relay/      the server: visitors, limits, bots
firmware/   ESP-IDF project for the ESP32-S3
web/        the trading page, plain HTML, CSS and JavaScript
tests/      tests for all of it
tools/      secrets, Windows hotspot and firewall
```

## Security

Browsers are treated as hostile: sizes, types and rates are checked before anything reaches the chip. The board trusts exactly one certificate, and the relay trusts only a board with the secret token. What the board stores is not encrypted, so whoever holds it can read its Wi-Fi password and token. Found a hole? Please [open an issue](https://github.com/DrunkTrader/exchange-on-chip/issues) without details and ask for a private contact.

## Contributing

Issues and pull requests are welcome. Run `ctest` first. If you change a rule in the engine, change it in the reference engine in `tests/engine_test.cpp` too. If a choice changes, add it to `DECISIONS.md` with what it costs.

## Say hello

I build things like this in the open. Follow along on X at [@whyyneeeraj](https://x.com/whyyneeeraj). If the project taught you something, a star helps others find it, and [sponsoring me on GitHub](https://github.com/sponsors/DrunkTrader) pays for the next odd idea.

## License

[MIT](LICENSE). The Geist fonts in `web/` have [their own license](web/geist-license.txt), the SIL Open Font License.
