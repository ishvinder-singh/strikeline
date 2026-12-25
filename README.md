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
- The simulator. It runs exchange, market, network and feed handler in simulated time. A seed fixes everything, so any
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
exchange restarts, or the connection for orders stalls or breaks. The last two do nothing here yet, because the client
of `sl_sim` only listens to the feed. The simulator checks that

- after each transaction, a feed handler that calls itself in sync has the same order book as the exchange;
- a feed handler does not call itself in sync if it has heard of a later packet, or claims one that was never sent;
- the feed handlers are in sync again some time after the last fault, unless one line lags over 1 ms behind the other;
- the exchange has the same book as the second, simpler exchange, after every 50 requests and at the end;
- the feed shows the trades that the exchange has recorded;
- no participant gets more messages accepted than its limit allows. So far only the simulator's own tests put this one
  under pressure: they have a client that quotes. Without a market maker, the fast traders in `sl_sim` have no targets.

If a run breaks a rule, `--shrink` leaves out faults for as long as the rule still breaks, and prints those that are
needed. As a trial, I made the feed handler treat a later packet as the next one. 8 of the first 20 runs failed, and one
of them shrank from ten faults to a single packet that was 501 ns late.

`--set sim.journal=FILE` writes a record of each run's events to a file. `python3 analysis/journal.py FILE` prints it.

## Linux

With the same tools as continuous integration:

```
docker build -t strikeline-dev .
docker run --rm -v "$PWD:/source:ro" strikeline-dev scripts/ci.sh g++-14 release
```
