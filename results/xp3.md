# Experiment 3

All times in microseconds, with order entry over kernel TCP. Commit 03dd319d5118, Intel(R) Core(TM) Ultra 5 125U, Linux 7.0.0-48-generic, 5 runs of 42 s each.

| Machine | Receiver | Time | p50 | p90 | p99 | p99.9 | Maximum | Runs that count |
|---|---|---|---|---|---|---|---|---|
| quiet | kernel | round trip | 30.1 | 33.2 | 42.3 | 210.1 | 632.2 | 5 of 5 |
| quiet | kernel | outside the market maker | 10.2 | 13.3 | 17.5 | 190.7 | 613.6 | 5 of 5 |
| quiet | kernel, busy polling | round trip | 30.2 | 34.3 | 42.3 | 208.9 | 652.3 | 4 of 5 |
| quiet | kernel, busy polling | outside the market maker | 10.4 | 13.4 | 16.8 | 190.7 | 619.3 | 4 of 5 |
| quiet | AF_XDP with a copy | round trip | 30.0 | 33.6 | 45.3 | 210.9 | 449.7 | 5 of 5 |
| quiet | AF_XDP with a copy | outside the market maker | 10.2 | 13.2 | 19.5 | 192.1 | 427.7 | 5 of 5 |
| busy | kernel | round trip | 50.0 | 59.2 | 95.8 | 405.9 | 2673.5 | 5 of 5 |
| busy | kernel | outside the market maker | 18.3 | 25.3 | 62.0 | 377.9 | 2651.3 | 5 of 5 |
| busy | kernel, busy polling | round trip | 48.8 | 56.5 | 95.1 | 410.3 | 3275.2 | 4 of 5 |
| busy | kernel, busy polling | outside the market maker | 20.2 | 27.2 | 65.1 | 380.5 | 3251.4 | 4 of 5 |
| busy | AF_XDP with a copy | round trip | 48.5 | 54.4 | 78.0 | 420.9 | 4521.5 | 4 of 5 |
| busy | AF_XDP with a copy | outside the market maker | 18.1 | 22.3 | 44.6 | 390.2 | 4487.9 | 4 of 5 |
