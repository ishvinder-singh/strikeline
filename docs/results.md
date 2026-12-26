# Results

All results so far come from the simulator. The speed of the live programs is not measured yet, so the simulator's costs
are assumptions: the market maker needs 1 µs for an event, 5 µs to price all options and 1 µs for each message. The price
moves are random numbers, except in [one experiment](#does-it-matter-with-real-prices).

**The random market is turbulent.** Its moves amount to a volatility of 77% per year. The 20 minutes of SPY in that
experiment had 11%.

I wrote down what I expected before the first run of each experiment. The scripts in `analysis/` contain it.

| Expected | Found |
|---|---|
| No policy for spending the messages is the best everywhere | Yes |
| With few messages, `reserve_delete` beats `worst_first` against a sniper with many messages, and loses to it against one with few | Yes, in all 24 markets with 15 or 25 messages per second |
| If the messages suffice for all quotes, it matters little which of the three policies that sort quotes by loss one takes | Yes: with 200 messages per second they differ in one market of 12, by 288 of 52,399 |
| Holding back the sniper's orders helps much if the market maker has many messages, and little if it has few | Half wrong: with one message in reserve, it also helps with few |
| Larger or more frequent moves do not change which policy is the best | Wrong: `worst_first` falls behind |
| With recorded moves and 15 or 25 messages per second, the same policy wins as with random ones | Wrong: the two policies are equal |
| Recorded moves come in groups, so with 50 messages per second `reserve_delete` wins against a sniper with many | Wrong: equal there too |
| With 15 or 25 messages per second, it pays to keep some for the next move | Yes, in all 12 comparisons |
| If `cost_based` expects a smaller loss, it does better against a sniper with few messages and worse against one with many | Yes, with 15 or 25 messages per second |
| In short gaps of the feed it is best to wait, in long ones to delete all quotes | Only the second half shows |
| Finding the volatility costs little if the true one is an SVI curve | Wrong: it costs a third of the captured edge |
| It costs more if the true one has a bump | Yes, without noise in the prices of the others |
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
by 1,748 to 47,146. Of all 32 markets in these runs, `reserve_delete` captures something in each, `cost_based` in 29,
`worst_first` in 15, `delete_requote` in 8 and `batch` in 6. The sniper needs 40 µs in all of them.

**More messages can make things worse.** If the sniper is faster than the market maker, may send 500 messages and nothing
delays its orders, `reserve_delete` loses 16,287 with 15 messages per second and 52,206 with 200, because it quotes more
of the time.

**A delay at the exchange can depend on one message in reserve.** Some exchanges hold back orders that would trade at once, so that a
market maker can change its quotes first. For `worst_first` with 15 messages, 100 µs of delay only reduce the loss to the
sniper from 36,825 to 28,576. For `reserve_delete` they reduce it from 18,219 to
0, because the message that it has kept back now arrives in time.

**Keeping messages for the next move pays.** The three policies that sort quotes do not use the last half of their messages
for quotes that lose nothing. Without that, all three do worse with 15 or 25 messages, `reserve_delete` by 686 to
1,514. To keep 80% instead of half costs all three 2 to 4% with 50 or 200 messages per second.

All numbers: [the 48 markets](../results/xp1.md), [the runs with other settings](../results/xp1_side.md)

### Does it matter with real prices?

Not in the 20 minutes that I tried. `worst_first` and `reserve_delete` ran again in the 48 markets, with the moves of SPY, a
fund that follows the S&P 500, on 30 December 2019 from 10:00 to 10:20 in New York. Each run has one of the minutes. The
simulated future follows the middle of SPY's best prices on Nasdaq, in its own ticks.

Both policies capture between 6,663 and 6,812 in every market. They differ by at most 61, and each 95% interval of the
difference includes 0. The price changed 0.2 times per second instead of 6.2, so even 15 messages per second sufficed. The
choice of the policy therefore matters in turbulent markets. How turbulent they must be, I have not measured.

`analysis/moves_from_itch.py` makes the moves from a file of Nasdaq. The data belongs to Nasdaq and is not in this
repository. [All numbers](../results/xp1_recorded.md)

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

## Repeat the experiments

```
cd analysis && uv run xp1.py
```

`xp1_side.py`, `xp2.py` and `xp5.py` work the same way. `xp1_recorded.py` needs a directory of moves; the text at the top of
`moves_from_itch.py` says how to make one. The first line of each CSV file in `results/` names the commit that
made it. I ran them on an Apple M4.
