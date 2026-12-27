# Results

The experiments ran in the simulator, and its costs are assumptions: the market maker needs 1 µs for an event, 5 µs to price
all options and 1 µs for each message. [The live programs](#how-fast-does-the-live-market-maker-react) need twice as long
until the first message has left. I repeated experiment 1 [with their
times](#does-it-matter-how-fast-the-market-maker-really-is), but not the other experiments. The price moves are random
numbers, except in [one experiment](#does-it-matter-with-real-prices).

**The random market is turbulent.** Its moves amount to a volatility of 95% per year (252 days of 6.5 hours), also because 3% of
them are four times as large as usual. The recorded moves in that experiment have 11 and 46%. The options count time around the
clock, on 365 days. In that time, the future moves with 220%, and the options are priced with 18 to 20%. So a run shows a
stressful minute and not an average one.

I decided what I expected before the first run of each experiment. For experiments 1, 2 and 5 it comes from a plan that is
older than the code and is not in this repository. The scripts in `analysis/` contain it.

After the first run, I reworded one expectation. The plan said that `reserve_delete` beats `worst_first` against "fast" snipers
and loses to it against "slow" ones. When I wrote that, snipers differed only in how many messages they may send, so the
script now says "many" and "few". If "fast" means a short reaction time, the expectation was wrong: whether the sniper needs
20 or 40 µs never changes which of the two is better with 15 or 25 messages per second.

| Expected | Found |
|---|---|
| No policy for spending the messages is the best everywhere | Yes |
| With few messages, `reserve_delete` beats `worst_first` against a sniper with many messages, and loses to it against one with few | Yes, in all 24 markets with 15 or 25 messages per second |
| If the messages suffice for all quotes, it matters little which of the three policies that sort quotes by loss one takes | Yes: with 200 messages per second they differ in one market of 12, by 288 of 52,399 |
| If the sniper is faster, holding back its orders helps much if the market maker has many messages, and little if it has few | The second half is wrong for the three policies that sort quotes by loss, and right for the other two |
| With larger or more frequent moves, every policy captures less | Yes, except `delete_requote` with 200 messages and larger moves, where no difference shows |
| They do not change which policy is the best | Wrong: `worst_first` falls behind |
| With the moves of a calm day and 15 or 25 messages per second, the same policy wins as with random ones | Wrong: the two policies are equal |
| Those moves come in groups, so with 50 messages per second `reserve_delete` wins against a sniper with many | Wrong: equal there too |
| With the moves of a turbulent day and 15 or 25 messages per second, the same policy wins as with random ones, but by less | Yes in 18 of 24 markets. In the other six, with 25 messages against a sniper with few, the difference is at most 21 and may be chance |
| With 50 or 200 messages per second, the two are equal on that day to within 1% | Wrong in one market of 24, where `reserve_delete` leads by 809 |
| With the times of the live market maker, no policy changes by more than 5% against a sniper that needs 20 µs, nor by more than 2% with a deferral | Yes |
| With them, against a sniper that needs 40 µs and has 500 messages, `worst_first` loses up to 10% if it has 200 | Wrong: it loses 94% |
| With them, one of the best policies is still the best in at least 44 of 48 markets | Yes, in all 48 |
| If the simulator is told the measured times, its median time to safe is within 10% of the live one, and its longest is less than half | Yes: 1%, and 9% of the live one |
| Its p99 is at least 20% too low | Wrong: 14 to 15% |
| AF_XDP makes the way of the market data shorter | Does not show over a virtual cable, on a quiet machine or on a busy one |
| With it, the way of the orders takes most of what remains | Open: the time in the calls that send them is not measured separately |
| With 15 or 25 messages per second, it pays to keep some for the next move. With 200 it matters little | Yes. With 200, the difference is at most 3% |
| If `cost_based` expects a smaller loss, it does better against a sniper with few messages and worse against one with many | Yes, with 15 or 25 messages per second |
| In short gaps of the feed it is best to wait, in long ones to delete all quotes | Only the second half shows |
| Which gaps are short depends on how often the price moves | Does not show: from 10 ms on, deleting is better at both rates |
| Finding the volatility costs little if the true one is an SVI curve | Wrong: it costs a third of the captured edge |
| It costs more if the true one has a bump | Yes, unless the volatilities in the others' prices are off by 2% |
| One fixed volatility per expiry is the worst choice | Yes |

Each point is the mean of 20 seeds of 60 s, and every variant gets the same seeds. **Captured edge** is how much better than
the options' true value the market maker trades, before the costs of hedging, in price units (0.01 index points) per
second. It is the **flow edge** from ordinary traders minus the **pick-off loss** to the sniper, a trader with fast data
that hits quotes with an old price. A market maker that never quotes loses nothing, so the full tables also show how
much of the time it had good quotes.

"10 moves per second" is how many the simulator draws. Those of less than half a tick change nothing, so the price changes
6.2 times per second.

## How should a market maker spend too few messages?

![Captured edge of five policies in 48 markets](../results/xp1.png)

After a move of the future, all quotes must change, and the exchange limits the messages per second. Five policies:

- `batch` replaces the quotes in a fixed order.
- `worst_first` begins with those that lose the most.
- `delete_requote` deletes all quotes as soon as one loses money, and then quotes again.
- `reserve_delete` works like `worst_first`, but keeps one message back. If the others do not suffice for all losing
  quotes, it deletes everything.
- `cost_based` does the same, but only if deleting costs less than the loss that it expects.

**It depends on the opponent.** With 15 or 25 messages per second for the market maker and 500 for the sniper,
`reserve_delete` beats `worst_first` in all 12 markets, by 12,435 to 28,586. With 20 for the sniper, it loses to it in all
12, by 609 to 1,484: the sniper cannot take many quotes, and a deletion also removes the good ones.

**That advantage of `worst_first` ends if the market gets rougher.** In more runs, the moves were twice as large, four times as frequent,
or both. With 15 or 25 messages, `worst_first` then falls behind `reserve_delete` against the sniper with few messages too,
by 1,748 to 47,146. Of the 24 rougher markets, `reserve_delete` captures something in each, `cost_based` in 21,
`worst_first` in 9, `delete_requote` in 5 and `batch` in 3. The sniper needs 40 µs in all of them.

**More messages can make things worse.** If the sniper is faster than the market maker, may send 500 messages and nothing
delays its orders, `reserve_delete` loses 16,287 with 15 messages per second and 52,206 with 200, because it quotes more
of the time.

**What a delay at the exchange is worth depends on the policy.** Some exchanges hold back orders that would trade at once, so
that a market maker can change its quotes first. This table shows the loss to a sniper that is faster than the market maker,
without a delay and with 100 µs:

| Messages per second | Sniper's messages | `batch` | `delete_requote` | `worst_first` | `reserve_delete` |
|---:|---:|---:|---:|---:|---:|
| 15 | 20 | 11,014 → 10,659 | 7,169 → 6,529 | 6,322 → 1,332 | 5,722 → 0 |
| 15 | 500 | 34,138 → 33,732 | 31,748 → 31,000 | 36,825 → 28,576 | 18,219 → 0 |
| 25 | 20 | 8,372 → 7,010 | 6,897 → 4,823 | 6,293 → 169 | 6,169 → 0 |
| 25 | 500 | 40,723 → 38,690 | 37,709 → 35,115 | 44,667 → 15,247 | 30,905 → 0 |

`reserve_delete` loses nothing any more, because the message that it has kept back now arrives in time.

**Keeping messages for the next move pays.** The three policies that sort quotes do not use the last half of their messages
to improve quotes that lose nothing. Without that, all three do worse with 15 or 25 messages, `reserve_delete` by 686 to
1,514. To keep 80% instead of half costs all three 2 to 4% with 50 or 200 messages per second.

All numbers: [the 48 markets](../results/xp1.md), [the runs with other settings](../results/xp1_side.md)

### Does it matter with real prices?

On a turbulent day it does if there are few messages, and on a calm one it does not. `worst_first` and `reserve_delete` ran
again in the 48 markets, with the moves of SPY, a fund that follows the S&P 500, from 10:00 to 10:20 in New York. Each run has
one of the minutes. The simulated future follows the middle of SPY's best prices, in its own ticks.

| | Random moves | 2 March 2020 | 30 December 2019 |
|---|---:|---:|---:|
| Volatility per year | 95% | 46% | 11% |
| Changes of the price per second | 6.2 | 1.2 | 0.2 |

The lead of `reserve_delete` in price units per second, from the lowest to the highest of six markets:

| Messages per second | Those of the sniper | Random moves | 2 March 2020 | 30 December 2019 |
|---:|---:|---:|---:|---:|
| 15 | 20 | -1,484 to -786 | -505 to -396 | -3 to +1 |
| 15 | 500 | +16,956 to +28,586 | +730 to +1,452 | -40 to +14 |
| 25 | 20 | -957 to -609 | -21 to -5 | -3 to -1 |
| 25 | 500 | +12,435 to +15,035 | +37 to +918 | -61 to +6 |
| 50 | 20 | -10 to -3 | 0 | -4 to -2 |
| 50 | 500 | -6 to +11,772 | 0 to +809 | -56 to +35 |
| 200 | 20 | 0 | 0 | 0 |
| 200 | 500 | 0 to +193 | 0 to +11 | -9 to +18 |

On the turbulent day, the 95% interval of the lead includes 0 in all six markets with 25 messages against a sniper with 20. With
15 messages it never does. For scale: except against a sniper that needs 20 µs and is not held back, both policies capture
between 5,161 and 6,727 on that day.

- I tried the calm day first, then looked for a turbulent one. I tried no other days, and not the other three policies.
- The prices of the calm day are from Nasdaq. Of the turbulent day I found only those of Nasdaq BX, a small exchange. There, the
  best prices of SPY were more than 6 cents apart for 70% of the time, and their middle flickered. So it counts only while they are
  at most 6 cents apart. The simulated price therefore moves later than the real one, and less often. I chose the limit before the
  first run: it is the widest one with which the volatility is about the same, 42 to 46%, whether one looks at the price every
  second or every minute.

`analysis/moves_from_itch.py` makes the moves from a file of Nasdaq. The data belongs to Nasdaq and is not in this repository. All
numbers: [the calm day](../results/xp1_recorded.md), [the turbulent day](../results/xp1_recorded_turbulent.md)

### Does it matter how fast the market maker really is?

Yes, if the sniper is only a little faster or slower. The simulator assumes that 6 µs pass before the first message is
written. The live market maker needs 12.9 µs for that, and about as long as assumed for each message (1.0 µs). With these
times, experiment 1 ran again.

- Against a sniper that needs 40 µs, the first message still arrives in time, after a median of 36 µs. Each further one
  takes over 1 µs more: 5% of the second messages come too late, 23% of the third and half of the fourth (200 messages
  per second, `worst_first`, seeds 1 to 3). Without a deferral and with 500 messages for the sniper, the captured edge
  changes like this:

| Messages per second | `batch` | `worst_first` | `delete_requote` | `reserve_delete` | `cost_based` |
|---:|---:|---:|---:|---:|---:|
| 15 | -30,346 → -30,367 | -25,711 → -26,310 | -27,457 → -27,603 | 2,875 → 2,126 | 2,359 → 1,339 |
| 25 | -34,163 → -35,451 | -9,916 → -17,503 | -30,996 → -31,215 | 5,047 → 793 | 4,939 → 834 |
| 50 | -23,586 → -32,951 | 6,116 → -2,889 | -16,552 → -16,447 | 6,120 → -1,698 | 6,122 → -1,393 |
| 200 | 6,194 → -19,174 | 6,508 → 376 | 6,562 → 6,418 | 6,508 → 376 | 6,508 → 376 |

- With 200 messages, `delete_requote` is now by far the best policy there. Its first message deletes all quotes, while the
  other policies need several messages to replace those that lose money.
- Against a sniper that needs 20 µs, nothing changes by more than 4%: even the first message came too late before.
- If the exchange holds back the sniper's orders for 100 µs or 1 ms, nothing changes by more than 1.3%.
- In all 48 markets, one of the policies that were the best before still is.

[All numbers](../results/xp1_measured.md)

## What should it do while it cannot see the market?

![Cost of a gap in the data by its length](../results/xp2.png)

Once per second, the packet of one move is lost on both lines, and a snapshot closes the gap later. Meanwhile the
market maker keeps its quotes, widens them or deletes them.

- I expected that keeping them is best in short gaps. The runs do not show that: up to 2 ms, they do not tell keeping
  and deleting apart. From 10 ms on, deleting costs less, with 10 and with 100 moves per second.
- Most of the damage is done before the market maker can act. With 10 moves per second and unchanged quotes, a gap of
  0.05 ms costs 9,423 price units and one of 50 ms 13,617.
- Widening at once is worse than doing nothing in gaps of up to 20 ms with 10 moves per second, and in gaps of 50 ms
  with 100.

[All numbers](../results/xp2.md)

## What does it cost to find the volatility yourself?

![Captured edge with the true, the fitted and a fixed volatility](../results/xp5.png)

"True" is told the volatility of the world. "Fitted" finds it in the others' prices. "Fixed" uses one volatility for all
strikes of an expiry and never changes it.

- Without noise in the others' quotes, "fitted" captures 3,459 price units per second, and "true" 5,257. Two more runs
  looked for the reason. If the volatility stands still, the difference is 543 instead of 1,798, so most of it comes from
  the movement of the volatility. A fit every 20 ms instead of every 100 ms only reduces it to 1,577.
- With a bump that no SVI curve can follow, the difference is 4,841 without noise. With 2% noise, the bump makes no clear
  difference.
- If the others' volatilities are off by 1% of their value or more, "fitted" loses money, although its curves are
  wrong by only 0.05 to 0.10 percentage points on average. With the bump, it already does so at 0.25%. "True" still
  earns.
- "Fixed" loses money in every case.

[All numbers](../results/xp5.md)

## How fast does the live market maker react?

It needs 19.4 µs (median) from the moment it has the packet with the new price until it has sent the last message that
replaces a quote that loses money, with order entry over kernel TCP. Before the optimisations it needed 48.1 µs.

| µs, order entry over kernel TCP | p50 | p90 | p99 | p99.9 | Maximum | p50 of each run |
|---|---:|---:|---:|---:|---:|---|
| Prices calculated, before | 18.1 | 18.3 | 18.9 | 37.3 | 125.8 | 18.0 to 18.1 |
| Prices calculated, now | 2.4 | 4.4 | 4.6 | 5.2 | 21.8 | 2.3 to 2.5 |
| First message sent, before | 33.4 | 36.1 | 39.5 | 68.1 | 243.2 | 33.1 to 33.7 |
| First message sent, now | 14.0 | 15.9 | 18.7 | 25.4 | 120.5 | 13.1 to 14.4 |
| **Reaction**: last message sent that replaces a losing quote, before | 48.1 | 53.0 | 59.0 | 94.6 | 328.2 | 47.2 to 49.1 |
| **Reaction**: last message sent that replaces a losing quote, now | 19.4 | 22.1 | 25.9 | 34.4 | 175.7 | 18.5 to 20.1 |
| Round trip, before | 84.4 | 98.0 | 112.6 | 221.8 | 1,085.6 | 82.6 to 89.9 |
| Round trip, now | 28.2 | 31.1 | 39.0 | 209.5 | 616.7 | 27.4 to 29.0 |

- **How:** both programs run on a laptop with an Intel Core Ultra 5 125U under Linux 7.0.0 and talk over its loopback
  interface, so there is no network card in these numbers. The hot path has a processor of its own, but the system is free
  to use it for other things too. The frequency governor is `performance`. The future moves 500 times per second, by at
  least two ticks each time, and every move makes quotes lose money. There are 198 options. Five runs of 42 s contain
  653,245 messages that replace losing quotes. No run and no value is left out.
- **Reaction** ends when the call of `send` returns. It does not include how long the packet waited in the kernel.
- **Round trip** begins before the exchange sends the packet and ends when it has read the last of those messages, so it
  includes both kernels. Part of its improvement comes from the exchange: it now reads several messages at once, and the 8
  to 12 µs that it needs to handle each one no longer count.
- **Repetition:** after a fix that changed, in a rare case, which messages leave together, I measured both versions
  again ([before](../results/latency_before_again.json), [now](../results/latency_again.json)). The median reaction was
  48.9 µs before and 18.8 µs now, the p99 65.2 and 24.1 µs. The medians of single runs overlap with those in the table,
  so the fix made no measurable difference. The table and the experiments keep the first measurement.
- **Moves without a reaction:** 0 before, 0 now. In the repetition, this compares the exchange's record of its moves
  with the reactions. The first measurement only used the market maker's own record, which can miss some.

What each step changed, as the median reaction in µs. Each line compares two versions that took turns on the laptop, for 3
to 5 runs of 10 s each.

| Step | Before | After | |
|---|---:|---:|---|
| Price the call and the put at one strike together | 47.3 | 38.4 | Kept |
| Sort small keys instead of the changes of quotes | 37.7 | 39.6 | Removed |
| Send all messages of an event with one system call | 37.3 | 29.4 | Replaced by the next step, because the first message left 6.3 µs later |
| Send the first message at once and the others together | 37.3 | 32.2 | Kept |
| Price all strikes of an expiry in loops over arrays | 31.4 | 28.3 | Kept |
| Allow vector instructions in these loops (`x86-64-v3`) | 28.3 | 26.0 | Kept |
| Do not let quotes that lose money wait for the others | 25.7 | 23.1 | Kept |
| Sort the changes by one number each | 23.1 | 20.8 | Kept |
| Link-time optimisation | 20.7 | 19.3 | Kept |
| Profile-guided optimisation, without the step above | 20.7 | 20.1 | Removed: runs differ by more |
| Huge pages for the market maker's memory | 19.0 | 19.1 | Removed: no gain |
| Prepared templates for messages | | | Not tried: the first message is built in 0.3 to 0.4 µs |
| Price only what changed | | | Not possible: a move of the future changes every option |
| Approximate prices with delta and gamma | | | Not tried: pricing takes 2.3 µs, and every result of the experiments would change |
| `SO_BUSY_POLL` | | | No use on the loopback interface: there is no network card whose queue could be polled |
| Keep other programs off the processor (core isolation) | | | Not tried yet: it needs a restart with other settings |

### Does the simulator predict the live programs?

Their medians, yes. The rare long delays, no. The simulator ran the scenario of the measurement with the same price moves.
It was told the medians of the live programs: how long they need, and how long the messages are on their way. The time to
safe begins with a move of the price and ends when no quote loses money any more. In µs, the median of five runs, with order
entry over kernel TCP:

| | Simulator | Live | Difference |
|---|---:|---:|---:|
| p50, before the optimisations | 85.7 | 84.9 | +1% |
| p50, now | 28.3 | 28.5 | -1% |
| p99, before the optimisations | 91.8 | 107.8 | -15% |
| p99, now | 33.1 | 38.7 | -14% |
| Longest, before the optimisations | 97.8 | 1,081.3 | -91% |
| Longest, now | 38.7 | 432.8 | -91% |

That the medians agree mostly shows that the simulator adds up its parts correctly, because the parts are measured medians
themselves. In the simulator, the same work always takes the same time, and there is no operating system that interrupts a
program. That may explain the rest; I have not measured it.

[All numbers](../results/xp6.md)

### Does it help to receive the market data around the kernel?

Not measurably, over a virtual cable. With AF_XDP, the packets with the future's price reach the market maker without
the receiving side of the kernel's network stack. The exchange still sends them through the kernel, and the orders go
over the kernel's TCP. In µs, with order entry over kernel TCP:

| Machine | Receiver | Round trip, p50 | p50 of single runs that count | Round trip, p99 | p99 of single runs that count | Outside the market maker, p50 | Runs that count |
|---|---|---:|---|---:|---|---:|---:|
| Quiet | Kernel | 30.1 | 29.7 to 30.6 | 42.3 | 40.0 to 46.8 | 10.2 | 5 of 5 |
| Quiet | Kernel, busy polling | 30.2 | 28.9 to 32.7 | 42.3 | 37.8 to 45.8 | 10.4 | 4 of 5 |
| Quiet | AF_XDP with a copy | 30.0 | 29.4 to 30.6 | 45.3 | 38.0 to 50.5 | 10.2 | 5 of 5 |
| Busy | Kernel | 50.0 | 47.3 to 55.3 | 95.8 | 63.9 to 114.2 | 18.3 | 5 of 5 |
| Busy | Kernel, busy polling | 48.8 | 47.7 to 53.2 | 95.1 | 68.4 to 110.3 | 20.2 | 4 of 5 |
| Busy | AF_XDP with a copy | 48.5 | 48.0 to 49.2 | 78.0 | 65.3 to 88.5 | 18.1 | 4 of 5 |

- The differences between the receivers are smaller than the spread between the runs with the kernel's sockets.
- **Expected:** AF_XDP makes the way of the market data shorter, but the way of the orders takes most of what remains.
  The first half does not show. The second one stays open: outside the market maker, the orders take at most the 10.2 of
  30.0 µs that both ways need together on the quiet machine. How long the calls take that send them is not measured
  separately. That time counts as part of the market maker's reaction.
- **How:** both programs run on the laptop, in network namespaces that a virtual cable connects. There, the kernel
  copies each packet for AF_XDP. I have not looked for the reason why nothing is gained, and not tried AF_XDP without
  that copy, which needs a network card that supports it.
- **Busy** means that a program copies memory on each of the eight processors that share no core with one of the four
  measured ones.
- A run counts if the exchange sent at least 99% of its packets at most 10 µs late. In those on the busy machine, 11 of
  266,613 moves had no reaction. I have not looked for the reason.
- **First try:** on the quiet machine, it showed no difference either. On the busy one, no run counted, because the load
  also ran on the cores of the exchange and the hot path. So I moved the load and repeated everything.

[All numbers](../results/xp3.md)

## Repeat the experiments

```
cd analysis && uv run xp1.py
```

`xp1_side.py`, `xp1_measured.py`, `xp2.py`, `xp5.py` and `xp6.py` work the same way. `xp1_recorded.py` needs a directory of
moves and a name for the results, such as `uv run xp1_recorded.py moves my_day`; the text at the top of `moves_from_itch.py`
says how to make the moves. The first line of each CSV file in `results/` names the commit that made it. I ran them on an
Apple M4.

The latency needs Linux on x86-64 and four free processors. The commit, the compiler and the settings are in the result files,
[before](../results/latency_before.json) and [now](../results/latency.json):

```
cmake --preset latency && cmake --build --preset latency
python3 analysis/latency.py build/latency --cpus 2,4,5,0 --output latency.json
```

The comparison with AF_XDP also needs root:

```
sudo python3 analysis/xp3.py build/latency --cpus 2,4,5,0
```
