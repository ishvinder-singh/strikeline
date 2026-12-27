# Design

This document explains how the parts fit together, and why. [protocol.md](protocol.md) describes the messages between
exchange and market maker, [results.md](results.md) what came out of the experiments.

## The parts

```
                 UDP: lines A and B, snapshots
   +----------+  ---- future ----------------------> +------------------------------------+
   |  world   |  ---- options ---------------------> |  market maker                      |
   |          |                                      |                                    |
   | exchange |                                      |  fit path  -- volatility -->  hot  |
   | traders  |  TCP: requests                       |            <-- own orders --  path |
   |          |  <---------------------------------- |                                    |
   +----------+  ----------------------------------> +------------------------------------+
                 TCP: answers and fills
```

- The **world** has the exchange, the future's price, a hidden volatility surface and all traders except the market maker:
  others who quote, takers, and snipers, whose orders hit quotes that a move of the future has made wrong.
- The **hot path** of the market maker follows the future, prices the options, sends quotes and hedges.
- The **fit path** follows the options' feed and finds the volatility in the prices of the others.

Each part is a class without a clock, sockets, files or threads. It gets events with a time, such as
`OnFeedPacket(now, ...)`, and hands what it does to a sink, such as `Send(message)`. Three things follow:

- The simulator and the live programs use the same code. They differ only in who calls the parts and where the sink leads.
- A test can put any event at any nanosecond.
- The same events lead to the same bytes. So a log of the input is enough to repeat a live run exactly.

`scripts/check_layering.py` checks which library may include which other one, and
`scripts/check_symbols.py` that the core libraries call neither the clock nor the operating system.

## The hot path

All events end in one function, `HotPath::Continue`. An event only changes the state. `Continue` then does what the state
allows, always in this order: tell the fit path about own orders, price the options, repeat a rejected deletion, set
the protection and reactivate quotes, act on a gap in the feed, hedge, run the policy. The reasons not to quote, such as a
gap, a missing curve or a lost connection, can therefore come and go in any order, and no combination needs code of its own.

After its start it allocates no memory, and it has no lock. Live, one thread runs it and polls the sockets without ever
waiting. Rings for one writer and one reader connect it to the fit path and to the thread that writes files. If the ring of
the journal is full, a record is lost and leaves a hole in the numbers, but the hot path goes on.

### Quotes on their way

A replaced quote can still trade until the exchange has processed the change, and a rejected change leaves the old quote in
the market. So `OrderState` keeps, for each side of an option, the last quote that the exchange has confirmed and
every change on its way. The position limit counts all of them, as if each had already traded.

After a lost connection, the market maker names the last fill it knows, and the exchange sends the later ones again. Only
when all of them have arrived does the market maker quote.

### The message limit

The exchange accepts at most so many requests in any second, not in each second of the clock. `MessageBudget` counts the
same way, but over a slightly longer time. The exchange counts a request when it arrives, and two requests can arrive
closer together than they were sent.

A move of the future makes many quotes wrong, and one message can replace 20 options. The policies of
[results.md](results.md) decide what to send if the messages do not suffice. `reserve_delete` and `cost_based` never use the
last message for quotes, so they can always delete all of them. Hedges leave that message too, with every policy.

### What makes it fast

- The changes of quotes are sorted by what the old quotes lose. The message for the worst ones leaves at once. The others
  that replace quotes which lose money follow with one system call, and only then those that improve a quote.
- The call and the put at one strike share most of their calculation, and all strikes of an expiry are priced in loops over
  arrays, which the compiler turns into vector instructions. A test checks that every price has the same bits as when it is
  calculated alone.
- Each change is sorted by one 64-bit number that holds its reason, its size and its place.

[results.md](results.md#how-fast-does-the-live-market-maker-react) shows what each step gained, and which ones did not help.

### Gaps in the feed

The exchange sends every packet on two lines and never again. `FeedHandler` takes whichever copy comes first. If both are
lost, it keeps up to 256 later packets and waits for the next snapshot, which contains all resting orders. The loss of
the last packet before a pause would show only at the next one, so the exchange sends heartbeats with the number of the
last packet.

If a snapshot describes the moment at which the book already is, the handler compares the digests of both. That finds
mistakes in the book that no packet loss explains.

## The fit path

Every 100 ms, it calculates the implied volatilities of the others' best prices and fits an SVI curve to each expiry.
For given `m` and `sigma`, SVI is linear in its three other parameters. A search over two parameters is therefore enough,
with a small linear problem in each step. A curve that allows butterfly arbitrage is not used.

The market maker must not learn from its own quotes. The feed names no participants, but the exchange tells each
participant the numbers of its orders, and the hot path passes them on. Orders younger than 5 ms do not count, because
this news may still be on its way. If some of it is lost, the fit path fits nothing until the next logon.

## Time and determinism

The simulator runs everything in one thread, in simulated time. Its events are packets, messages, moves, orders of
traders and timers. A message takes a fixed time plus a random one. The market maker needs time too: 1 µs for an event, 5 µs
to price all options and 1 µs for each message. These numbers are assumptions.
[The live programs](results.md#how-fast-does-the-live-market-maker-react) need twice as long until the first message has left.

A seed and a configuration fix a run. The same run gives the same journal, byte for byte, with GCC and Clang, on ARM, x86-64
and in WebAssembly. That takes

- own versions of `exp`, `log` and the normal distribution, because those of the standard libraries differ in the last bit;
- own random numbers, because the standard leaves open how its distributions use a generator;
- `-ffp-contract=off`, because a multiplication and an addition in one instruction round differently.

`tests/data/golden_journals.json` has the hashes of nine sets of runs, and every platform must reproduce them.

## Finding mistakes

A test that compares code with itself proves little, so most checks use a second source:

| What | Compared with |
|---|---|
| Matching and order books | A second exchange with slow, simple containers, after random requests |
| Messages and journals | Decoders in Python |
| Prices, implied volatilities, fits, maths functions | SciPy and mpmath |
| The whole system | A worked example that a separate Python model has calculated |
| Results of a run | The same numbers, calculated in Python from the journal |
| A live run | A replay of its input, and the exchange's own records |

The simulator draws faults from the seed and checks after each event what must always hold, for example that the market maker
knows every quote that may rest at the exchange. Failing runs can be shortened to the faults that matter.
`scripts/mutations.py` plants 17 bugs, one at a time, and checks that the test meant for each one fails.

## What is simplified

- One market maker and one underlying. The others who quote do not react to it.
- Snipers send their orders a fixed time after each move, against all quotes that lose money then, as far as their messages
  allow. They do not react to changes of the volatility.
- Interest rates are 0, the options are European, and their time to expiry stands still during a run.
- The future moves at random times by random amounts, and 3% of the moves are four times as large as usual. All of it is
  invented, not fitted to a real market. The future moves about eleven times as much as the volatility in the options'
  prices implies.
- The future always has a bid and an ask, one tick apart, for 100 contracts each. After a trade they are filled up again.
- The formats are not those of a real exchange, although the ideas come from Eurex T7.
