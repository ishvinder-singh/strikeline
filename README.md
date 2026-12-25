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

## Build and test

CMake 3.28, Ninja, Python 3.10 and a C++20 compiler:

```
cmake --preset release && cmake --build --preset release && ctest --preset release
```

On Linux with the same tools as continuous integration:

```
docker build -t strikeline-dev .
docker run --rm -v "$PWD:/source:ro" strikeline-dev scripts/ci.sh g++-14 release
```
