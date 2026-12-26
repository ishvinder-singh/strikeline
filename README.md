# Strikeline

An options market maker in C++20, and the simulated exchange it trades on.
[Run it in your browser](https://ishvinder-singh.github.io/strikeline/).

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
- The volatility fit. Every 100 ms, the market maker calculates the implied volatilities of the others' prices, without its
  own quotes, and fits an SVI curve to those of each expiry. It rejects curves that would allow arbitrage. In quotes whose
  curve is older than 2 s, it widens its spread.
- The simulator. It runs exchange, market, network and market maker in simulated time. A seed fixes everything, so any
  run can be repeated bit for bit.
- The live programs for Linux. The exchange and the market maker run as two processes that talk over UDP multicast and
  TCP, with the same code as in the simulator. A third program checks afterwards what they have recorded.
- AF_XDP, which bypasses the kernel network stack for receiving the future's market data. The options' market data and the
  orders still go through the kernel.
- The viewer. It replays a run at any speed, follows a live one, and runs the simulator itself, also in a browser.

## Results

All results are from the simulator, with 20 seeds of 60 s for each point. Captured edge is how much better than the
options' true value the market maker trades, before the costs of hedging, in price units per second. A sniper is a
trader with fast data that hits quotes with an old price. I wrote down what I expected before the first run.

### How should a market maker spend too few messages?

![Captured edge of five policies in 48 markets](results/xp1.png)

After a move of the future, all quotes must change, and the exchange limits the messages per second. Five policies:

- `batch` replaces the quotes in a fixed order, and `worst_first` begins with those that lose the most.
- `delete_requote` deletes all quotes as soon as one loses money, and then quotes again.
- `reserve_delete` works like `worst_first`, but keeps one message back. If the others do not suffice for all losing
  quotes, it deletes everything.
- `cost_based` does the same, but only if deleting costs less than the loss that it expects.

What came out:

- As expected, no policy wins everywhere. With 15 or 25 messages per second, it depends on how much the sniper may
  send. With 500 messages per second for the sniper, `reserve_delete` beats `worst_first` in all 12 markets, by 12,435
  to 28,586. With 20, it loses to it in all 12, by 609 to 1,484.
- If the sniper is faster than the market maker, may send 500 messages and nothing delays its orders, more messages
  for the market maker make things worse. `reserve_delete` loses 16,287 with 15 messages per second and 52,206 with
  200, because it quotes more of the time.
- Some exchanges hold back orders that would trade at once, so that a market maker can change its quotes first. I
  expected that to help little if the market maker has too few messages. For `worst_first` with 15 messages, 100 µs of
  delay only reduce the loss to the sniper from 36,825 to 28,576. But for `reserve_delete` they reduce it from 18,219
  to 0, because the message that it has kept back now arrives in time.

[results/xp1.md](results/xp1.md) has all numbers.

### What should it do while it cannot see the market?

![Cost of a gap in the data by its length](results/xp2.png)

Once per second, the packet of one move is lost on both lines, and a snapshot closes the gap later. Meanwhile the
market maker keeps its quotes, widens them or deletes them.

- I expected that keeping them is best in short gaps. The runs do not show that: up to 2 ms, they do not tell keeping
  and deleting apart. From 10 ms on, deleting costs less, with 10 and with 100 moves per second.
- Most of the damage is done before the market maker can act. With 10 moves per second and unchanged quotes, a gap of
  0.05 ms costs 9,423 price units and one of 50 ms 13,617.
- Widening at once is worse than doing nothing in gaps of up to 20 ms with 10 moves per second, and in gaps of 50 ms
  with 100.

[results/xp2.md](results/xp2.md) has all numbers.

### What does it cost to find the volatility yourself?

![Captured edge with the true, the fitted and a fixed volatility](results/xp5.png)

I compared three market makers. "True" is told the volatility of the world. "Fitted" finds it in the others' prices.
"Fixed" uses one volatility for all strikes of an expiry and never changes it.

- I expected the fit to cost little if the world's volatility is an SVI curve. That was wrong. Without noise in the
  others' quotes, "fitted" captures 3,459 price units per second, and "true" 5,257. If the volatility stands still,
  the difference is 543 instead of 1,798. A fit every 20 ms instead of every 100 ms only reduces it to 1,577.
- As expected, the fit costs more if the volatility has a bump that no SVI curve can follow: 4,841 without noise. With
  2% noise, the bump makes no clear difference.
- If the others' volatilities are off by 1% of their value or more, "fitted" loses money, although its curves are
  wrong by only 0.05 to 0.10 percentage points on average. With the bump, it already does so at 0.25%. "True" still
  earns.
- "Fixed" loses money in every case.

[results/xp5.md](results/xp5.md) has all numbers. `cd analysis && uv run xp1.py` repeats the first experiment, and
`xp2.py` and `xp5.py` the others.

## Build and test

CMake 3.28, Ninja, Python 3.10 and a C++20 compiler:

```
cmake --preset release && cmake --build --preset release && ctest --preset release
```

On Linux, it also needs Clang, which compiles the filter for AF_XDP, and the packages `libbpf-dev` and `libxdp-dev`.

## Simulate

```
build/release/apps/sl_sim scenarios/default.ini --set sim.profile=hostile --set world.duration=20s --seeds 1-100 --shrink
```

This runs 100 markets of 20 s, each with one to eleven faults: packets are lost, repeated or late, lines go dead, the
connection for orders stalls or breaks, the market maker pauses or restarts, the volatility fit has no results for some
time, or the exchange restarts. The simulator checks that

- after each transaction, a feed handler that calls itself in sync has the same order book as the exchange;
- a feed handler does not call itself in sync if it has heard of a later packet, or claims one that was never sent;
- the feed handlers are in sync again some time after the last fault, unless one line lags over 1 ms behind the other;
- the exchange has the same book as the second, simpler exchange, after every 50 requests and at the end;
- the feed shows the trades that the exchange has recorded;
- no participant gets more messages accepted than its limit allows;
- the market maker's view of its quotes and positions fits the exchange's, also with messages in flight;
- its position in an option stays within its limit, also if any of its quotes trades;
- the volatility fit does not take the market maker's own orders for those of others, or counts it if the news of these
  orders was late or lost;
- with the two policies that keep a message back, it can always delete all quotes, and with any policy, none is left
  after a deletion;
- the exchange refuses none of its messages, with two exceptions: quotes sent before the market maker could know that the
  exchange blocks them, and messages over the limit if the connection stalls or its delays vary more than expected;
- its kill switch does not act, because none of these faults is a reason for it;
- it quotes again some time after the last fault, and is never without quotes for long after that, unless it needs its
  messages for hedges, or the exchange refuses its quotes because others quote wrong prices.

With `--draw`, each seed also draws the settings: the policy, the limits, the delays, the rate of moves and, instead of
`fitted`, whether the market maker knows the volatility.

If a run breaks a rule, `--shrink` leaves out faults for as long as the rule still breaks, and prints those that are
needed. As a trial, I made the feed handler treat a later packet as the next one. 14 of the first 20 runs failed, and
one of them shrank from nine faults to a single packet lost on one of the two lines.

`--set sim.journal=FILE` writes a record of each run's events to a file. `python3 analysis/journal.py FILE` prints it.

## Watch a run

```
build/release/apps/sl_view run.slj
build/release/apps/sl_view world.slj maker.slj
```

The first command replays the journal of a simulation, the second one shows the two journals of a live run, also while they
grow. Without a file, `sl_view` simulates what you set up in its window. It shows

- each quote as fresh, stale, being replaced or just hit;
- the volatility from the market's prices, the fitted curves and the hidden ones;
- the messages available, the state of the feeds, and the results so far.

You can click on a time, jump to the next move of the future, lost packet, hit or deletion, and slow time down 10,000
times. Then you see the market maker and the sniper race for the old quotes, which takes less than 0.1 ms.

The two programs of a live run have different clocks. The viewer compares them by the packets that both have recorded, so
it shows the market maker too early by the time of the fastest packet.

On macOS, Apple Clang builds the viewer. On Linux, it needs `-DSL_VIEWER=ON` and the packages for OpenGL and X11 in the
[Dockerfile](Dockerfile); there I have built it, but not opened its window. With Emscripten 7.0.5, it becomes
[the demo page](https://ishvinder-singh.github.io/strikeline/), which holds the simulator and sends nothing to a server:

```
emcmake cmake -S . -B build/browser -DCMAKE_BUILD_TYPE=Release && cmake --build build/browser --target sl_view_app
python3 -m http.server --bind 127.0.0.1 --directory build/browser/page
```

In Chrome on an Apple M4, it simulates 10 s in about 0.2 s and draws 60 frames per second. Its journals have the same hash
as those of the native program.

## Run it live

On Linux, in two terminals:

```
build/release/apps/sl_world scenarios/live.ini --set live.journal=world.slj
build/release/apps/sl_maker scenarios/live.ini --set live.journal=maker.slj --set live.wire_log=maker.slw
```

One thread of the market maker does all the work between a packet and the answer. It never waits and allocates no memory
after its start, and while it is connected, it uses only the system calls that receive and send. A second thread fits
the volatility. A third one writes the journal, and a log of everything that the first one received and sent. Ctrl-C
deletes all quotes, waits up to 100 ms for the confirmation and ends the program. Then

```
build/release/apps/sl_verify --world world.slj --maker maker.slj --wire-log maker.slw
```

compares the files: the market maker's book with the exchange's snapshots, its fills and positions with the exchange's
trades, and the message limit. It also gives the logged input to a new market maker, which must send the same messages,
byte for byte. With `live.fit_log=fit.slw` for `sl_maker` and `--fit-log fit.slw` for `sl_verify`, it does the same with the
volatility fit.

With `--set live.state_file=FILE`, the exchange still knows its fills after a restart. Without it, a market maker that was
connected before the restart stops, because the exchange has forgotten its fills and numbers everything from 1 again.

### Around the kernel's network stack

With `--set live.receiver=afxdp`, `sl_maker` receives the future's feed through AF_XDP. A
[filter](bpf/feed_filter.bpf.c) in the network driver recognises these packets by their IP address and port, and puts them
into memory that the market maker shares with the kernel. The hot path then receives the feed without any system call. It
checks the headers, lengths and checksums itself, because the kernel no longer does. The options' feed and the orders
still go through the kernel.

This needs root and a network interface other than loopback, which never finishes its checksums. On a network card with
several receive queues, `scripts/steer_feed.sh` first has to direct the feed to queue 0. The market maker checks that when
it starts, so the exchange must already be running. The script also stops the card from hiding VLANs from the filter,
which would otherwise take their packets for the feed. `live.bind_mode` says whether the network card may write into the
shared memory itself or the kernel copies each packet. I have only run AF_XDP over virtual cables, which need the copy, so
I have tried neither the script nor the mode without a copy.

### Tests

`tests/e2e/run.sh` runs both programs in two network namespaces, joined by a virtual cable. The tests lose, repeat and
reorder packets, cut the cable for 11 s, fill the disk, kill either program with `kill -9` and start it again, and count
the system calls. With AF_XDP, they also compare each packet that the exchange sent with the log of the hot path, and
check that other ports, other addresses, fragments, packets with IP options and TCP still reach the kernel, and that no
filter remains after a `kill -9`. They need root:

```
docker run --rm --privileged -v "$PWD:/source:ro" strikeline-dev tests/e2e/run.sh
```

## Linux

With the same tools as continuous integration:

```
docker build -t strikeline-dev .
docker run --rm -v "$PWD:/source:ro" strikeline-dev scripts/ci.sh g++-14 release
```
