# Low-Latency Backtesting and Execution Engine

Event-driven C++20 engine that rebuilds an order-by-order (L3) limit order book and
simulates how a strategy's orders would have executed, with latency, queue position,
fees, slippage and market impact. Python bindings via pybind11.

## Quick start (Linux, g++ 11+, CMake 3.20+)

    pip install numpy pybind11
    cmake -S . -B build -DPython_EXECUTABLE=$(which python3)
    cmake --build build -j
    ctest --test-dir build --output-on-failure
    ./build/backtest                     # four strategies on synthetic data
    ./build/bench                        # throughput, latency, memory, threading
    PYTHONPATH=build python3 python/run_example.py

Sanitizers: add `-DBT_SANITIZE=address` or `-DBT_SANITIZE=thread`.
C++ only: add `-DBT_PYTHON=OFF`.

## Architecture

    CSV / NumPy / generator
             |  MarketEvent (Add, Reduce, Trade)      [optional reader thread + SPSC ring]
             v
    Engine ── OrderBook (pooled L3 book)
      |  ▲ orders, cancels   (order latency + jitter)
      |  │ execution reports (report latency)
      v  │ snapshots         (market-data latency)
    Strategy ── Gateway (pre-trade risk, position from reports only)

| Path | Contents |
|---|---|
| `include/bt/order_book.hpp` | Book reconstruction |
| `include/bt/pool.hpp` | Free-list memory pool (`std::pmr`) |
| `src/engine.cpp` | Event scheduling, matching, costs, risk, P&L |
| `include/bt/strategies.hpp` | Market maker, momentum, mean reversion, imbalance |
| `include/bt/runner.hpp`, `spsc.hpp` | Single-thread, pipeline and parallel runners |
| `bindings/`, `python/` | Python module, examples, LOBSTER converter |

## Execution model

**Order types.** Market and IOC cancel any remainder; FOK fills completely or not at
all; Limit takes what it can and rests the rest.

**No look-ahead.** An order sent at time `t` executes against the book as of
`t + latency`. Market events win timestamp ties. Strategies receive delayed copies of
top-of-book and learn of fills only through delayed reports. A test checks that
truncating future data leaves earlier fills unchanged.

**Queue position.** Every book order has an arrival sequence number. A resting
simulated order fills when a trade hits an order that arrived after it, a trade goes
through its price, or an incoming order crosses it.

**Costs.** Maker/taker fees in bps. Taker fills walk visible depth, and liquidity
already taken stays unavailable until replenished. Impact is linear in size, decays
exponentially and is only applied adversely. Slippage is fill price minus the mid seen
at decision time, so negative means you captured spread.

**Risk.** Max order size, worst-case position (including orders in flight), max open
orders and a loss kill switch.

## Multithreading

A single book is inherently sequential, so matching is not parallelised. Instead:

* `run_pipeline`: reading/parsing on one thread, simulation on another.
* `run_parallel`: independent backtests across threads, sharing read-only data.

Both are tested to give the same results as single-threaded runs.

## Benchmarks

2M synthetic events, GCC 13 `-O3`, **single-core** shared container. Expect different
numbers on your hardware.

| Measurement | Result |
|---|---|
| Book only, heap | 13.2 M events/s, 1,537,776 allocations |
| Book only, pool | 16.5 M events/s, 13 allocations, 256 KB pool |
| Full engine | 8.5 to 9.4 M events/s |
| Per event (market maker) | p50 151 ns, p99 367 ns, p99.9 673 ns |
| CSV run, 1 thread / 2 threads | 5.7 / 5.2 M events/s |
| 8-backtest sweep, 1 to 8 threads | no speedup (one core) |
| Peak process RSS | 88 MB, mostly the event array |

The threading rows only show overhead, because there was one core. Run `./build/bench`
on a multi-core machine before drawing conclusions about scaling.

## Data

The built-in data is **synthetic**, so strategy P&L says nothing about real markets.
CSV format: `ts_ns,type(A|R|T),order_id,side(B|S),price_ticks,qty`, where side is that
of the resting order. `python/lobster_convert.py` converts LOBSTER message files
(written from the published format, not yet run on a real file).

## Limitations

* Simulated orders do not change how historical participants behave.
* Impact and latency parameters are placeholders, not calibrated to any venue.
* One instrument per engine; no auctions, halts, hidden orders or self-trade prevention.
* Only book allocations are pooled. The engine's queues, order tracking and fill log
  still use the standard heap.
* Strategy parameters are untuned. Use a fresh strategy instance for every run.
