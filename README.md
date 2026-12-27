# Strikeline

An options market maker in C++20, and the simulated exchange it trades on.
[Run it in your browser](https://ishvinder-singh.github.io/strikeline/).

A market maker keeps hundreds of quotes in the market. When the price moves, many of them are wrong at once, and faster
traders hit them. The exchange limits how many messages the maker may send. This project asks how to spend a limited
number of messages, and how fast a C++ system can do it.

![The viewer with 198 options, the messages available, the volatility curves and the results so far](docs/viewer.png)

The viewer, 3.12 s into a simulated run. The future has just risen. A sniper has bought at one of the old prices (white),
other quotes are stale too (orange), and a message that replaces those of eight options is under way (green).

The parts:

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

[docs/design.md](docs/design.md) explains how the parts work together, and why.

## Results

The live market maker reacts within 19.4 µs (median, p99 25.9 µs) on a laptop, with order entry over kernel TCP. That is the
time from the packet with a new price until the last message has left that replaces a quote which loses money, with 198
options. Before the optimisations it needed 48.1 µs. [What each step
gained](docs/results.md#how-fast-does-the-live-market-maker-react)

Receiving the future's market data with AF_XDP made no measurable difference over a virtual cable, where the kernel
still copies each packet. [The measurement](docs/results.md#does-it-help-to-receive-the-market-data-around-the-kernel)

All other results are from the simulator, with 20 seeds of 60 s for each point. The price moves are random numbers and amount to a
volatility of 95% per year, so this is a turbulent market. How long the market maker needs to react is an assumption
here, shorter than what I measured, except where the text says otherwise.

Captured edge is how much better than the options' true value the market maker trades, before the costs of hedging, in price
units per second. A sniper is a trader with fast data that hits quotes with an old price. [docs/results.md](docs/results.md)
compares what I expected with what came out.

### How should a market maker spend too few messages?

![Captured edge of five policies in 48 markets](results/xp1.png)

- With 15 or 25 messages per second against a sniper with many, it is best to keep one message back, and to delete all quotes
  when the others do not suffice (`reserve_delete`). Against a sniper with few messages, replacing the worst quotes first
  (`worst_first`) captures more, by 609 to 1,484 price units per second. If the moves are twice as large or four times as
  frequent, it falls behind there too.
- With recorded moves of SPY, it depends on the day. In 20 turbulent minutes of March 2020, a volatility of 46%, the same
  policies win as with random moves, but by less: with 15 messages per second, by 396 to 1,452. In 20 calm minutes of December 2019, a
  volatility of 11%, both captured the same to within 1%.
- If the sniper is faster, more messages can make things worse: `reserve_delete` then loses more with 200 messages per
  second than with 15.
- With the times that I measured for the live programs, a sniper that needs 40 µs is faster than all but the market maker's first
  messages. If both may send many, `worst_first` then captures 376 instead of 6,508. `delete_requote`, which deletes all quotes with one
  message, still captures 6,418.
- If the exchange holds back the sniper's orders for 100 µs, `reserve_delete` with 15 messages loses nothing to it any
  more, and `worst_first` still loses 28,576 instead of 36,825.

### What should it do while it cannot see the market?

![Cost of a gap in the data by its length](results/xp2.png)

From 10 ms on, deleting all quotes costs less than keeping them. In gaps of up to 2 ms, the runs do not tell the two apart.
I had expected that keeping them is better there.

### What does it cost to find the volatility yourself?

![Captured edge with the true, the fitted and a fixed volatility](results/xp5.png)

A third of the captured edge, even if the fitted curve has the right shape and nobody quotes wrong prices. I had
expected little. Once the volatilities in the others' quotes are off by 1% of their value, the market maker loses money.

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

## A similar project

[shockbook](https://github.com/vtalla-hq/shockbook) also simulates a market maker and snipers in C++20, but asks about the
exchange: which of continuous matching, a speed bump and batch auctions protects the market maker best. It has one asset,
constant latencies and no limit on messages. This project asks what the market maker should do: with hundreds of options,
too few messages, lossy data and a volatility that it has to find itself. It also runs live, over a network.

## Licence

[MIT](LICENSE). The viewer includes Dear ImGui, ImPlot and GLFW, which have their own licences.
