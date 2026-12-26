Time to safe in µs: from a move of the price until no quote loses money any more. The median of 5 runs of 42 s with
the same moves, and in brackets the lowest and the highest run. Live: order entry over kernel TCP.

| Version | | Simulator | Live | Difference |
|---|---|---:|---:|---:|
| before the optimisations | p50 | 85.7 (85.6 to 85.7) | 84.9 (83.1 to 90.4) | +1% |
| before the optimisations | p99 | 91.8 (91.7 to 91.9) | 107.8 (107.5 to 119.0) | -15% |
| before the optimisations | longest | 97.8 (95.3 to 99.4) | 1,081.3 (867.2 to 1,086.1) | -91% |
| now | p50 | 28.3 (28.3 to 28.3) | 28.5 (27.8 to 29.5) | -1% |
| now | p99 | 33.1 (33.0 to 33.2) | 38.7 (36.6 to 43.3) | -14% |
| now | longest | 38.7 (37.6 to 41.1) | 432.8 (233.8 to 617.2) | -91% |

Settings of the simulator, from the medians of the live measurements:

- before the optimisations: `cost_event` 1000ns, `cost_reprice` 29651ns, `cost_message` 2743ns, `delay_line_a` 17426ns, `delay_line_b` 19426ns, `delay_tcp` 17426ns, `delay_jitter` 1000ns, `exchange_cost` 0ns
- now: `cost_event` 1000ns, `cost_reprice` 11944ns, `cost_message` 1009ns, `delay_line_a` 3393ns, `delay_line_b` 5393ns, `delay_tcp` 3393ns, `delay_jitter` 1000ns, `exchange_cost` 0ns
