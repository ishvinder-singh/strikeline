Edges in price units per second, the mean of 20 seeds of 60s, and the 95% bootstrap interval over the
seeds for the difference to `true`. The noise is the standard deviation of the volatilities in the others' quotes,
as a share of the true one: 1% of a volatility of 20% is 0.2 percentage points.
A rejected side is one side of a quote that the exchange does not accept, mostly because it would trade at once.

| Shape | Noise | Source | Captured edge | Less than `true` | Flow edge | Pick-off loss | Rejected sides | Good live share |
|---|---:|---|---:|---:|---:|---:|---:|---:|
| svi | 0.00% | true | 5,257 |  | 5,276 | 19 | 0.0% | 68.4% |
| svi | 0.00% | fitted | 3,459 | 1,798 (1,658 to 1,941) | 3,842 | 384 | 0.0% | 50.9% |
| svi | 0.00% | fixed | -12,407 | 17,664 (16,338 to 18,913) | 532 | 12,939 | 40.2% | 25.3% |
| svi | 0.25% | true | 4,194 |  | 4,211 | 18 | 0.1% | 68.4% |
| svi | 0.25% | fitted | 1,722 | 2,471 (2,360 to 2,583) | 2,223 | 500 | 0.1% | 36.2% |
| svi | 0.25% | fixed | -12,545 | 16,739 (15,334 to 17,965) | 418 | 12,963 | 39.4% | 24.8% |
| svi | 1.00% | true | 2,489 |  | 2,489 | 0 | 9.7% | 52.0% |
| svi | 1.00% | fitted | -3,128 | 5,617 (5,288 to 5,953) | 627 | 3,755 | 9.5% | 15.1% |
| svi | 1.00% | fixed | -20,365 | 22,854 (20,529 to 24,874) | 482 | 20,848 | 34.8% | 25.8% |
| svi | 2.00% | true | 1,944 |  | 1,944 | 0 | 21.4% | 39.3% |
| svi | 2.00% | fitted | -11,159 | 13,103 (12,442 to 13,806) | 331 | 11,490 | 20.2% | 10.6% |
| svi | 2.00% | fixed | -31,283 | 33,227 (29,489 to 36,335) | 490 | 31,773 | 31.2% | 25.7% |
| bumped | 0.00% | true | 5,396 |  | 5,397 | 1 | 0.0% | 69.7% |
| bumped | 0.00% | fitted | 555 | 4,841 (4,659 to 5,051) | 2,720 | 2,165 | 0.0% | 38.2% |
| bumped | 0.00% | fixed | -11,319 | 16,715 (15,453 to 18,158) | 848 | 12,167 | 22.9% | 31.2% |
| bumped | 0.25% | true | 4,161 |  | 4,181 | 20 | 0.1% | 68.0% |
| bumped | 0.25% | fitted | -640 | 4,801 (4,675 to 4,913) | 1,655 | 2,296 | 0.3% | 27.8% |
| bumped | 0.25% | fixed | -11,292 | 15,452 (14,178 to 16,824) | 678 | 11,969 | 23.2% | 30.8% |
| bumped | 1.00% | true | 2,466 |  | 2,466 | 0 | 9.7% | 51.6% |
| bumped | 1.00% | fitted | -4,462 | 6,928 (6,727 to 7,138) | 594 | 5,056 | 9.8% | 14.6% |
| bumped | 1.00% | fixed | -18,589 | 21,055 (18,474 to 23,564) | 571 | 19,161 | 20.0% | 31.7% |
| bumped | 2.00% | true | 1,832 |  | 1,832 | 0 | 21.6% | 37.5% |
| bumped | 2.00% | fitted | -10,457 | 12,289 (11,539 to 13,126) | 331 | 10,788 | 20.1% | 10.5% |
| bumped | 2.00% | fixed | -25,787 | 27,619 (23,920 to 31,210) | 574 | 26,361 | 19.8% | 31.5% |

How good the accepted fits are: their distance from the true volatility at the strikes, in percentage points.

| Shape | Noise | Mean error | Largest error | Rejected fits |
|---|---:|---:|---:|---:|
| svi | 0.00% | 0.005 | 0.039 | 0.0% |
| svi | 0.25% | 0.012 | 0.903 | 0.0% |
| svi | 1.00% | 0.049 | 1.337 | 6.4% |
| svi | 2.00% | 0.099 | 1.044 | 9.2% |
| bumped | 0.00% | 0.026 | 0.214 | 0.0% |
| bumped | 0.25% | 0.030 | 0.620 | 1.3% |
| bumped | 1.00% | 0.057 | 1.272 | 4.4% |
| bumped | 2.00% | 0.103 | 1.294 | 3.7% |

Side runs without noise, with an SVI curve:

| Change | `true` | `fitted` | Less than `true` |
|---|---:|---:|---:|
| none | 5,257 | 3,459 | 1,798 (1,658 to 1,941) |
| volatility stands still | 6,357 | 5,813 | 543 (444 to 640) |
| fit every 20 ms | 5,257 | 3,680 | 1,577 (1,421 to 1,739) |
