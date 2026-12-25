# Strikeline

An options market maker in C++20, and the simulated exchange it trades on.

A market maker keeps hundreds of quotes in the market. When the price moves, many of them are wrong at once, and faster
traders hit them. The exchange limits how many messages the maker may send. This project asks how to spend a limited
number of messages, and how fast a C++ system can do it.

**Status:** under construction. Done so far:

- The base library. Its maths functions and random numbers gave the same bits on every platform tested (macOS, Linux on
  two CPU types, WebAssembly).
- The exchange: matching, mass quotes, message limits, protection for market makers, the data feed and order entry.
  [docs/protocol.md](docs/protocol.md) describes its messages. A second, simpler exchange checks it: both get the same
  random requests, and their answers, feeds and books must agree after each one.
- The feed handler. It rebuilds the order books from two lossy lines and regular snapshots, and never asks for a packet
  again.
- The market: a future that moves, options priced from a hidden volatility surface, and traders with and without fast
  data.
- The market maker. It prices the options, quotes both sides of each, and hedges with the future. Five policies decide
  which quotes to change first when the messages do not suffice for all. Two of the
  policies keep a message back, so that all quotes can always be deleted. It stops quoting when it cannot see the
  market, and has a kill switch.
- The simulator. It runs exchange, market, network and market maker in simulated time. A seed fixes everything, so any
  run can be repeated bit for bit.

## Build and test

CMake 3.28, Ninja, Python 3.10 and a C++20 compiler:

```
cmake --preset release && cmake --build --preset release && ctest --preset release
```

## Simulate

```
build/release/apps/sl_sim scenarios/base.ini --set sim.profile=hostile --set world.duration=20s --seeds 1-100 --shrink
```

This runs 100 markets of 20 s, each with one to ten faults: packets are lost, repeated or late, lines go dead, the
connection for orders stalls or breaks, the market maker pauses or restarts, or the exchange restarts. The simulator
checks that

- after each transaction, a feed handler that calls itself in sync has the same order book as the exchange;
- a feed handler does not call itself in sync if it has heard of a later packet, or claims one that was never sent;
- the feed handlers are in sync again some time after the last fault, unless one line lags over 1 ms behind the other;
- the exchange has the same book as the second, simpler exchange, after every 50 requests and at the end;
- the feed shows the trades that the exchange has recorded;
- no participant gets more messages accepted than its limit allows;
- the market maker's view of its quotes and positions fits the exchange's, also with messages in flight;
- its position in an option stays within its limit, also if any of its quotes trades;
- with the two policies that keep a message back, it can always delete all quotes, and with any policy, none is left
  after a deletion;
- the exchange refuses none of its messages, with two exceptions: quotes sent before the market maker could know that the
  exchange blocks them, and messages over the limit if the connection stalls or its delays vary more than expected;
- its kill switch does not act, because none of these faults is a reason for it;
- it quotes again some time after the last fault, and is never without quotes for long after that, unless it needs its
  messages for hedges.

With `--draw`, each seed also draws the settings: the policy, the limits, the delays and the rate of moves.

If a run breaks a rule, `--shrink` leaves out faults for as long as the rule still breaks, and prints those that are
needed. As a trial, I made the feed handler treat a later packet as the next one. 14 of the first 20 runs failed, and
one of them shrank from nine faults to a single packet lost on one of the two lines.

`--set sim.journal=FILE` writes a record of each run's events to a file. `python3 analysis/journal.py FILE` prints it.

## Linux

With the same tools as continuous integration:

```
docker build -t strikeline-dev .
docker run --rm -v "$PWD:/source:ro" strikeline-dev scripts/ci.sh g++-14 release
```
