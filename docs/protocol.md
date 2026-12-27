# Protocol of the simulated exchange

The exchange publishes market data over UDP and takes orders over TCP. Both formats are binary with fixed layouts. The
ideas come from Eurex T7; the formats are this project's own and compatible with no real exchange.

## Common definitions

- Integers are little-endian. `u8` to `u64` are unsigned, `i32` is signed. No layout has hidden padding.
- A field called `zero` is reserved: senders write 0, receivers ignore it.
- Times are in nanoseconds of the sender's clock.
- Prices are in **price units** of 0.01 index points. A valid price is a positive multiple of the tick: 50 price units for
  the future, 10 for options.
- Quantities are in contracts, from 1 to 10,000 per order.
- Instrument 0 is the future. Instruments from 1 are the options, in ascending order of expiry, then strike, then call
  before put. Both sides know the contracts beforehand.
- Side: 0 = bid, 1 = ask. Product and channel: 1 = future, 2 = options.
- The **epoch** starts at 1 and rises by 1 when the exchange restarts, unless it has lost its memory: then it is 1 again.
- Order IDs and trade IDs each start at `(epoch - 1) * 2^40 + 1` and rise by 1 across both products. So neither is used
  twice, unless the exchange has lost its memory.

## Market data

The feed names every resting order but no participant. There are two channels, future and options. Each has three UDP
streams: line A, line B and snapshots. Lines A and B carry the same packets, so a packet lost on one line usually
arrives on the other. Nothing can be requested again: a receiver that has missed a packet on both lines waits for a
snapshot.

A packet has at most 1,400 bytes: one `PacketHeader`, then `msg_count` messages that fill the rest exactly.

### PacketHeader, 24 bytes

| Offset | Type | Field | Meaning |
|---:|---|---|---|
| 0 | `u64` | `seq` | Packet number, see below |
| 8 | `u64` | `send_time_ns` | |
| 16 | `u16` | `epoch` | |
| 18 | `u16` | `length` | Bytes of the packet, with this header |
| 20 | `u8` | `channel` | 1 = future, 2 = options |
| 21 | `u8` | `kind` | 0 = incremental, 1 = snapshot, 2 = heartbeat |
| 22 | `u8` | `msg_count` | |
| 23 | `u8` | `flags` | Bit 0: last packet of the transaction or of the snapshot cycle |

- **Incremental** packets are numbered from 1 in each channel and epoch, without holes.
- A **heartbeat** has no messages. It follows when a channel has sent no incremental packet for the heartbeat interval,
  and is repeated at that interval. Its `seq` is the number of the last incremental packet, so it reveals that a packet is
  missing even if nothing follows it.
- **Snapshot** packets have their own numbers from 1.

### Messages

Every message starts with its `size` and `type`. Packets of the kind "incremental" contain types 1 to 4, snapshots types 1,
5 and 6.

`OrderAdd`, 24 bytes: a new order rests behind all others at its price.

| Offset | Type | Field | Meaning |
|---:|---|---|---|
| 0 | `u16` | `size` | 24 |
| 2 | `u8` | `type` | 1 |
| 3 | `u8` | `side` | |
| 4 | `u16` | `instrument` | |
| 6 | `u16` | `zero` | |
| 8 | `u64` | `order_id` | |
| 16 | `i32` | `price` | |
| 20 | `i32` | `qty` | Open quantity |

`OrderDelete`, 16 bytes

| Offset | Type | Field | Meaning |
|---:|---|---|---|
| 0 | `u16` | `size` | 16 |
| 2 | `u8` | `type` | 2 |
| 3 | `u8` | `side` | |
| 4 | `u16` | `instrument` | |
| 6 | `u16` | `zero` | |
| 8 | `u64` | `order_id` | |

`OrderReduce`, 24 bytes: the order keeps its place in the queue.

| Offset | Type | Field | Meaning |
|---:|---|---|---|
| 0 | `u16` | `size` | 24 |
| 2 | `u8` | `type` | 3 |
| 3 | `u8` | `side` | |
| 4 | `u16` | `instrument` | |
| 6 | `u16` | `zero` | |
| 8 | `u64` | `order_id` | |
| 16 | `i32` | `new_qty` | Open quantity after the change |
| 20 | `u32` | `zero` | |

`OrderExecute`, 32 bytes: a resting order has traded. When its open quantity reaches 0 it is gone; no `OrderDelete` follows.

| Offset | Type | Field | Meaning |
|---:|---|---|---|
| 0 | `u16` | `size` | 32 |
| 2 | `u8` | `type` | 4 |
| 3 | `u8` | `side` | Of the resting order |
| 4 | `u16` | `instrument` | |
| 6 | `u16` | `zero` | |
| 8 | `u64` | `order_id` | Of the resting order |
| 16 | `u64` | `trade_id` | |
| 24 | `i32` | `price` | |
| 28 | `i32` | `qty` | Executed quantity |

`SnapshotBegin`, 24 bytes

| Offset | Type | Field | Meaning |
|---:|---|---|---|
| 0 | `u16` | `size` | 24 |
| 2 | `u8` | `type` | 5 |
| 3 | `u8` | `zero` | |
| 4 | `u32` | `order_count` | Number of `OrderAdd` in this cycle |
| 8 | `u64` | `last_seq` | The snapshot shows the book after this incremental packet |
| 16 | `u64` | `cycle` | Rises by 1 with each cycle |

`SnapshotEnd`, 24 bytes

| Offset | Type | Field | Meaning |
|---:|---|---|---|
| 0 | `u16` | `size` | 24 |
| 2 | `u8` | `type` | 6 |
| 3 | `u8` | `zero` | |
| 4 | `u32` | `order_count` | As in `SnapshotBegin` |
| 8 | `u64` | `cycle` | As in `SnapshotBegin` |
| 16 | `u64` | `book_digest` | See below |

### Transactions

All changes that one request makes in one channel form a transaction. A transaction that does not fit into one packet
continues in the next, and only the last packet has flag bit 0. Between two packets of a transaction the book may show
states that never existed for traders, so receivers evaluate it only after the last one.

The messages stand in the order in which the book changes:

- **Mass quote:** for each entry, first the removed sides, bid before ask, then the new sides, bid before ask. A side that
  keeps its place and falls in quantity gives an `OrderReduce` among the new sides.
- **Order:** one `OrderExecute` for each resting order that trades, then an `OrderAdd` if the rest of the order stays.
- **Many deletions at once:** sorted as in a snapshot.

The exchange itself keeps a bid and an ask of 100 contracts in the future's book. If an order trades with one of them, the
same transaction then replaces it by a new order of 100 at the same price. If the future moves, a transaction deletes both
and adds them at new prices, bid before ask. Such a new order can meet orders of participants. It then trades with them
first and still rests with 100 contracts.

### Snapshots

A cycle is a `SnapshotBegin`, one `OrderAdd` for each resting order, and a `SnapshotEnd`. The orders are sorted by
instrument, bid before ask, best price first, then by their place in the queue.

`book_digest` is the 64-bit FNV-1a hash over all orders in this sequence. Each order contributes 19 bytes: `instrument`
(`u16`), `side` (`u8`), `order_id` (`u64`), `price` (`i32`) and open quantity (`i32`).

## Order entry

A participant has one TCP connection. Every message starts with this header.

### Header, 16 bytes

| Offset | Type | Field | Meaning |
|---:|---|---|---|
| 0 | `u16` | `length` | Bytes of the message, with this header: 16 to 1,304 |
| 2 | `u8` | `type` | |
| 3 | `u8` | `flags` | Bit 0, only from the exchange: resent after a logon |
| 4 | `u32` | `seq` | Message number of the sender |
| 8 | `u64` | `send_time_ns` | For information |

The client numbers its messages from 1 in each connection. The exchange numbers its messages for each participant, and
goes on with the numbers in a new connection or epoch. If it has crashed, it may use the numbers of its last messages
again, but never those of fills. A `Reject` before the logon has the number 0.

A `length` out of range or an unknown `type` ends the connection.

### Session

1. The first message must be `Logon`. The exchange answers with `LogonAck`, or with `Reject` and the end of the connection.
   It also refuses a `last_fill_seq` above the number of its last message.
2. The exchange then sends all fills with a number above `last_fill_seq` again, with their original numbers and flag bit
   0. New messages follow them. Other lost messages are not sent again, so a client that has just logged on accepts jumps
   in the numbers.
3. After the logon, each side sends a heartbeat when it has sent nothing for 1 s, and closes the connection when it has
   received nothing for 3 s. The exchange also closes a connection without a logon after 3 s.
4. When a connection ends, the exchange deletes all quotes and orders of the participant. A second logon of the same
   participant ends the first connection.
5. The exchange keeps up to 1 MB for a client that reads too slowly, and closes the connection if it needs more.

### Message limit

The exchange accepts at most `throttle_limit` requests in any time span of `throttle_window_ns`. A request accepted at
time *t* counts until just before *t* + `throttle_window_ns`. A request above the limit is rejected and does not count.
After `reject_limit` such rejects in a row the exchange ends the connection. `Logon` and `Heartbeat` are free. All other
requests count, also when they are rejected for another reason, and so does a `Heartbeat` with a wrong length.

### Requests

`Logon`, type 1, 32 bytes

| Offset | Type | Field | Meaning |
|---:|---|---|---|
| 16 | `u32` | `participant` | |
| 20 | `u32` | `last_fill_seq` | Number of the last `Fill` that the client has processed, 0 if none |
| 24 | `u16` | `version` | 1 |
| 26 | `u16` | `zero` | |
| 28 | `u32` | `zero` | |

`Heartbeat`, type 2, 16 bytes: the header alone.

`MassQuote`, type 3, 24 bytes, then `entry_count` times `QuoteEntry`

| Offset | Type | Field | Meaning |
|---:|---|---|---|
| 16 | `u8` | `product` | 2: only options have quotes |
| 17 | `u8` | `entry_count` | 1 to the limit in `LogonAck` |
| 18 | `u16` | `zero` | |
| 20 | `u32` | `zero` | |

`QuoteEntry`, 20 bytes

| Offset | Type | Field | Meaning |
|---:|---|---|---|
| 0 | `u16` | `instrument` | |
| 2 | `u8` | `sides` | Bit 0 = bid, bit 1 = ask. A side whose bit is 0 stays as it is |
| 3 | `u8` | `zero` | |
| 4 | `i32` | `bid_price` | |
| 8 | `i32` | `bid_qty` | 0 deletes the side |
| 12 | `i32` | `ask_price` | |
| 16 | `i32` | `ask_qty` | 0 deletes the side |

A participant has at most one quote for each instrument and side. A new quote replaces the old one. It keeps its order ID
and its place in the queue if the price is the same and the quantity is not above the open quantity; otherwise it is a
new order behind all others at its price. Quotes never trade on arrival: a side that would cross the best opposite price
is rejected.

An error in one side empties that side, and the rest of the message still counts. If an entry has quantities for both
sides and its bid is at or above its ask, both sides are in error. These errors reject the whole message and leave the
old quotes in place: a length that does not fit `entry_count`, no entries or too many, an unknown instrument, the same
instrument twice, and an entry with no side selected.

`DeleteAllQuotes`, type 4, 24 bytes: deletes all quotes of the participant. `ReactivateQuotes`, type 7, 24 bytes: allows
quotes again after protection has acted.

| Offset | Type | Field | Meaning |
|---:|---|---|---|
| 16 | `u8` | `product` | 2 |
| 17 | `u8` | `zero` | |
| 18 | `u16` | `zero` | |
| 20 | `u32` | `zero` | |

`NewOrder`, type 5, 40 bytes

| Offset | Type | Field | Meaning |
|---:|---|---|---|
| 16 | `u64` | `client_order_id` | Must be above those of all accepted orders, also from earlier connections in this epoch |
| 24 | `i32` | `price` | |
| 28 | `i32` | `qty` | |
| 32 | `u16` | `instrument` | |
| 34 | `u8` | `side` | |
| 35 | `u8` | `tif` | 0 = day, 1 = immediate or cancel |
| 36 | `u32` | `zero` | |

A day order rests until it is filled or the connection ends; there is no message to cancel it. If an order meets an
order or quote of the same participant, its rest is cancelled.

The exchange may **defer** orders in options: an order whose price meets the best price of the other side on arrival
waits for a fixed time and then enters as if it had just arrived. An order is deferred once at most. Quotes and
`DeleteAllQuotes` are never deferred, so a market maker can withdraw a quote while the order that would hit it waits.

`SetProtection`, type 6, 32 bytes

| Offset | Type | Field | Meaning |
|---:|---|---|---|
| 16 | `u64` | `window_ns` | 0 switches protection off |
| 24 | `i32` | `volume_limit` | 0 switches protection off; a negative one is rejected with reason 6 |
| 28 | `u8` | `product` | 2 |
| 29 | `u8` | `zero` | |
| 30 | `u16` | `zero` | |

When quotes of the participant have traded more than `volume_limit` contracts within `window_ns`, the exchange lets the
incoming order finish, deletes all quotes of the participant, sends `QuotesDeleted`, and rejects mass quotes until
`ReactivateQuotes`. The end of the connection clears the setting.

### Responses

Responses come in the order in which the requests are processed. A fill that arrives before the answer to a request
belongs to the time before that request.

`LogonAck`, type 65, 48 bytes

| Offset | Type | Field | Meaning |
|---:|---|---|---|
| 16 | `u64` | `throttle_window_ns` | |
| 24 | `u32` | `throttle_limit` | 0 = no limit |
| 28 | `u32` | `reject_limit` | |
| 32 | `u16` | `epoch` | |
| 34 | `u16` | `max_quote_entries` | At most 64 |
| 36 | `u32` | `session_id` | Rises by 1 at each logon of this participant. If not, the exchange has lost its memory |
| 40 | `u32` | `resent_fills` | Number of fills that follow with flag bit 0 |
| 44 | `u32` | `window_used` | Requests that still count against the limit |

`Heartbeat`, type 66, 16 bytes: the header alone.

`Ack`, type 67, 24 bytes: answers types 4, 6 and 7.

| Offset | Type | Field | Meaning |
|---:|---|---|---|
| 16 | `u32` | `request_seq` | `seq` of the request |
| 20 | `u32` | `count` | Quotes deleted, else 0 |

`MassQuoteAck`, type 68, 32 bytes, then one status byte for each entry, then zeros up to a multiple of 8

| Offset | Type | Field | Meaning |
|---:|---|---|---|
| 16 | `u64` | `first_order_id` | 0 if no side has status 1 |
| 24 | `u32` | `request_seq` | |
| 28 | `u8` | `entry_count` | |
| 29 | `u8` | `zero` | |
| 30 | `u16` | `zero` | |

A status byte holds the bid in bits 0 to 3 and the ask in bits 4 to 7:

| Status | Meaning | The side is now |
|---:|---|---|
| 0 | Not selected | Unchanged |
| 1 | New quote | Resting with a new order ID |
| 2 | Kept its place | Resting with the same order ID |
| 3 | Deleted, or nothing to delete | Empty |
| 4 | Rejected: would cross | Empty |
| 5 | Rejected: bad price, quantity or pair | Empty |
| 6 | Rejected: no capacity | Empty |

The sides with status 1 have consecutive order IDs from `first_order_id`, in the order of the entries, bid before ask.

`Reject`, type 69, 24 bytes

| Offset | Type | Field | Meaning |
|---:|---|---|---|
| 16 | `u32` | `request_seq` | |
| 20 | `u8` | `reason` | |
| 21 | `u8` | `zero` | |
| 22 | `u16` | `zero` | |

| Reason | Meaning |
|---:|---|
| 1 | Malformed: wrong length for the type, unknown side or time in force, or an error of a whole mass quote not listed below |
| 2 | First message was not `Logon`; the connection ends |
| 3 | Above the message limit |
| 4 | Unknown instrument, or in a mass quote one that is not an option |
| 5 | Bad price |
| 6 | Bad quantity |
| 7 | Quotes are blocked until `ReactivateQuotes` |
| 8 | `client_order_id` is not above those of all accepted orders |
| 9 | No capacity: too many orders, price levels or deferred orders |
| 10 | Wrong message number; the connection ends |
| 11 | Not allowed: a refused logon (the connection ends), a quote by a participant without that right, or a `product` without quotes |

`OrderAck`, type 70, 40 bytes. A deferred order gets a second one when it enters, or a `Reject` with reason 9.

| Offset | Type | Field | Meaning |
|---:|---|---|---|
| 16 | `u64` | `client_order_id` | |
| 24 | `u64` | `order_id` | 0 while deferred |
| 32 | `u32` | `request_seq` | |
| 36 | `u8` | `status` | 0 = accepted, 1 = deferred |
| 37 | `u8` | `zero` | |
| 38 | `u16` | `zero` | |

`OrderDone`, type 71, 32 bytes: follows the fills if a quantity is left that does not rest.

| Offset | Type | Field | Meaning |
|---:|---|---|---|
| 16 | `u64` | `client_order_id` | |
| 24 | `i32` | `unfilled_qty` | |
| 28 | `u8` | `reason` | 1 = rest of an immediate-or-cancel order, 2 = met an own order |
| 29 | `u8` | `zero` | |
| 30 | `u16` | `zero` | |

`Fill`, type 72, 56 bytes

| Offset | Type | Field | Meaning |
|---:|---|---|---|
| 16 | `u64` | `order_id` | The participant's own order or quote |
| 24 | `u64` | `client_order_id` | 0 for a quote |
| 32 | `u64` | `trade_id` | |
| 40 | `i32` | `price` | That of the resting order |
| 44 | `i32` | `qty` | |
| 48 | `i32` | `leaves_qty` | Still open after this fill |
| 52 | `u16` | `instrument` | |
| 54 | `u8` | `side` | The participant's side |
| 55 | `u8` | `is_quote` | 1 = quote, 0 = order |

`QuotesDeleted`, type 73, 24 bytes

| Offset | Type | Field | Meaning |
|---:|---|---|---|
| 16 | `u32` | `count` | |
| 20 | `u8` | `product` | 2 |
| 21 | `u8` | `reason` | 1 = protection has acted |
| 22 | `u16` | `zero` | |
