# Protocol

Two conversations. The relay and the chip talk in bytes, the relay and browsers talk in JSON.

## Relay and chip

The chip opens one WebSocket to `wss://RELAY:8443/chip`. It accepts only the relay's own certificate and shows its token in the `Authorization` header. The code is `protocol/include/exchange/messages.hpp`, which both sides compile.

A frame is one binary WebSocket message of at most 1,024 bytes. It holds one or more messages:

| Bytes | Field |
|---|---|
| 1 | type |
| 1 | body length |
| 4 | sequence number |
| length | body |

All numbers are little-endian. Every type has one fixed length. A frame with an unknown type, a wrong length, an enum value without a name, or bytes left over is refused, and the connection is closed.

| Type | Message | Direction | Sequence number | Body |
|---|---|---|---|---|
| 1 | Hello | to chip | next event the relay expects | version 1 |
| 2 | Command | to chip | its place in the command stream | type 1, side 1, order type 1, account 2, price 2, quantity 2, order 4 |
| 3 | Ack | to chip | next event the relay expects | none |
| 17 | Hello | to relay | next command the chip expects | version 1, boot ID 4, oldest event held 4 |
| 18 | Event | to relay | its place in the event stream | command 4, last 1, type 1, reason 1, side 1, account 2, counterparty 2, price 2, quantity 2, order 4, resting order 4 |
| 19 | Stats | to relay | 0 | see `struct Stats` |

The numbers after each field are bytes. The enum values are those of `exchange.hpp`, counted from 0.

### Nothing is lost and nothing runs twice

A sequence number is a place in a queue. The chip's command queue and event queue count their entries from the start of the program, and those counts are the numbers on the wire.

- The chip takes a command only if it carries exactly the next number.
- An event stays in the chip's queue until the relay confirms it with an Ack.
- The relay keeps a command until it has the last event of its answer.
- The relay never has more than 256 unanswered commands. The chip's queue holds 512, because a restarted relay does not know what the old one left there. It adds one Reset and sends nothing else until that is answered.
- The engine takes a command only when there is room for all 66 events it could cause.

### Connecting

1. The chip says Hello: its boot ID, the next command it expects, the oldest event it still has.
2. The relay says Hello: the next event it expects.
3. Both continue from there.

| What happened | The relay sees | What it does |
|---|---|---|
| The connection broke | the same boot ID | resends the commands the chip did not get, receives the events it did not get |
| The chip restarted | a new boot ID | drops old commands, sends Reset, opens every account again, counts a crash |
| The relay restarted | a boot ID it does not know | sends Reset. Visitors are new too, because the relay keeps them only in memory |

Old commands never go to a restarted chip. Order IDs start over there, so an old cancel could hit somebody else's order.

A new chip connection replaces the old one. After lost Wi-Fi the old one can look alive to the relay for seconds.

## Browser and relay

JSON text messages on `/ws`, at most 512 bytes from the browser.

From the browser:

| Message | Fields |
|---|---|
| `hello` | `token` from an earlier `welcome`, or nothing |
| `order` | `id`, `side` buy or sell, `kind` limit, ioc or market, `price` 1 to 1023, `quantity` 1 to 1000 |
| `cancel` | `id`, `order` |

`id` is a whole number from 0 to 2,147,483,647 that the browser picks. The answer repeats it. For anything else the answer has `null` there.

To the browser:

| Message | When | Content |
|---|---|---|
| `status` | on connect and on change | chip online, simulated, paused, season, crashes |
| `book` | on connect | every price level as `[side, price, quantity]` |
| `levels` | up to 10 a second | the levels that changed, 0 means gone |
| `trades` | at once | price, quantity, side of the incoming order, names of buyer and seller |
| `welcome` | after `hello` | token, name, whether this is only a spectator |
| `account` | up to 10 a second | cash, shares, both reserved amounts, open orders |
| `result` | at once | `id`, `ok`, then `order` or `reason` |
| `fill` | at once | a trade of your own order: order, side, price, quantity, who with, and whether your order was the waiting one |
| `cancelled` | at once | an order the exchange cancelled, with the reason |
| `idle` | after 30 minutes without a message | the account was given back |
| `leaders` | every second | the ten richest accounts, bots marked |
| `chip` | every second | the chip's Stats |
| `error` | at once | the message made no sense or came too fast |

The relay closes a connection with a reason the page must respect:

| Code | Meaning | The page |
|---|---|---|
| 4001 | the same visitor opened another page | waits until the visitor asks for the account back |
| 4002 | too many pages or connections from this address | waits until the visitor tries again |
| other | the connection broke | reconnects by itself, more slowly each time |

The first `trades` message on a connection is history. A new season has no message of its own: `season` in `status` goes up, and everything older is gone. For one order the messages come in this order: `result`, each `fill`, `cancelled` if a rest was cancelled, `trades`, and `account` within 0.1 s.

## Limits

| What | Limit |
|---|---|
| Orders and cancels per visitor | 5 a second, 10 at once |
| Orders waiting in the book per visitor | 8 |
| Visitors with an account | 500, the others watch |
| New connections and messages per address | 20 a second, 60 at once |
| Open pages, and remembered visitors, per address | 10 each. A new visitor replaces the one who has been away longest |
| Orders and cancels from all visitors | 200 a second, about a fifth of the 1,076 the chip answered over the test network |
| Unsent data per browser | 256 KB, then it is disconnected |

For IPv6 the first half of the address counts, because one customer owns the whole second half. 500 times 8 orders leaves room in the chip's 4,096 slots, so visitors cannot fill the book and lock others out.

## Admin

`POST /admin/pause`, `/admin/resume` and `/admin/reset` on the browser port, with the header `Authorization: Bearer <admin_token>`. They work only on the relay's own machine and not through a proxy. Reset starts a new season.
