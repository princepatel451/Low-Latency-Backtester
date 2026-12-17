# Low-Latency Backtesting and Execution Engine (`lle`)

Event-driven C++20 engine that reconstructs an order-by-order (L3) limit order book and simulates how a strategy's orders would have executed under realistic market microstructure constraints: network/processing latency, queue position, fees, slippage, market impact, and pre-trade risk limits. Includes Python bindings via `pybind11` and NumPy.

---

## Architecture

```text
CSV / NumPy / Synthetic Generator
         │  MarketEvent (Add, Reduce, Trade)   [optional reader thread + SPSC ring]
         ▼
   Engine ── OrderBook (pooled L3 book)
     │  ▲  orders & cancels   (order_latency + latency_jitter)
     │  │  execution reports  (report_latency)
     ▼  │  snapshots          (md_latency)
   Strategy ── Gateway (pre-trade risk, position from reports only)
```

| Path | Contents |
|---|---|
| [`include/bt/types.hpp`](include/bt/types.hpp) | Fixed-point tick prices, nanosecond timestamps, `MarketEvent`, `Snapshot`, `ExecReport` |
| [`include/bt/order_book.hpp`](include/bt/order_book.hpp) | L3 limit order book (`Add` / `Reduce` / `Trade`) with per-level intrusive FIFO queues and arrival sequence numbers |
| [`include/bt/pool.hpp`](include/bt/pool.hpp) | Size-classed free-list `std::pmr::memory_resource` backed by 64 KB chunks |
| [`include/bt/engine.hpp`](include/bt/engine.hpp), [`src/engine.cpp`](src/engine.cpp) | Discrete-event simulation loop, latency queues, matching, fees, impact, risk checks, and metrics |
| [`include/bt/portfolio.hpp`](include/bt/portfolio.hpp) | Average-cost position accounting (`realized`, `unrealized`, `fees`, `equity`) |
| [`include/bt/strategies.hpp`](include/bt/strategies.hpp) | Built-in `MarketMaker`, `Momentum`, `MeanReversion`, and `Imbalance` strategies |
| [`include/bt/runner.hpp`](include/bt/runner.hpp), [`include/bt/spsc.hpp`](include/bt/spsc.hpp) | Single-thread (`run`, `run_stream`), lock-free 2-thread pipeline (`run_pipeline`), and thread-pool sweep (`run_parallel`) |
| [`include/bt/data.hpp`](include/bt/data.hpp), [`src/data.cpp`](src/data.cpp) | Deterministic synthetic L3 generator and streaming `std::from_chars` CSV reader/writer |
| [`apps/backtest.cpp`](apps/backtest.cpp) | CLI backtest runner for built-in strategies on synthetic or CSV data |
| [`apps/analysis.cpp`](apps/analysis.cpp) | Strategy comparison and execution cost / latency / liquidity sensitivity analysis |
| [`bench/bench.cpp`](bench/bench.cpp) | Throughput, P50/P95/P99/P99.9 latency, heap-vs-pool, memory, CPU utilization, and scaling benchmarks |
| [`tests/test_engine.cpp`](tests/test_engine.cpp) | Unit & integration test suite covering book, matching, latency, risk, accounting, and concurrency |
| [`bindings/bindings.cpp`](bindings/bindings.cpp), [`python/`](python/) | `pybind11` module (`lle`), NumPy zero-copy dtypes, examples, and LOBSTER converter |
| [`REPORT.md`](REPORT.md) | Full verification, strategy comparison, execution cost analysis, and performance engineering report |

---

## Core Functionalities

### 1. Execution & Microstructure Model
* **Order Types**: `Market` and `IOC` cancel any unfilled remainder; `FOK` fills completely or cancels with zero partial execution; `Limit` takes available liquidity up to the limit price and rests any remainder.
* **No Look-Ahead**: An order sent at `t` executes against the book as of `t + order_latency (+ jitter)`. Market events win timestamp ties. Strategies receive `md_latency`-delayed top-of-book `Snapshot`s and update their `Gateway::position()` only when `report_latency`-delayed `ExecReport`s arrive.
* **Exact L3 Queue Priority**: Every resting book order has a monotonic arrival sequence number (`seq_`). A resting simulated `Limit` order fills when a `Trade` hits an order behind it (`a.seq > queue_seq`), a `Trade` trades through its limit price, or an incoming `Add` crosses its limit price. Multiple simulated orders at the same price fill in strict FIFO order.
* **Costs, Liquidity & Impact**: Maker/taker fees in bps (negative = rebate). Taker fills walk visible depth, and consumed liquidity stays unavailable until replenished by new `Add`s. Market impact is linear in filled size, decays exponentially (`impact_decay`), and is applied strictly adversely. Slippage is measured against the `mid` seen at order decision time.
* **Pre-Trade Risk (`Gateway::submit`)**: Enforces `max_order_qty`, `max_open_orders`, worst-case `max_position` (including in-flight pending orders), and a `max_loss` kill switch.

### 2. Built-in Strategies
* **`MarketMaker`**: Quotes passive `Limit` orders on both sides around an inventory-skewed fair price, only canceling/re-quoting when the target moves beyond `tolerance` to preserve queue priority.
* **`Momentum` (Moving Average Crossover)**: Fast/slow EMA crossover on `mid`, aggressing with `IOC` orders.
* **`MeanReversion`**: Exponentially weighted z-score of `mid`, entering with `IOC` and exiting with `Market` orders.
* **`Imbalance` (Order Flow Imbalance)**: Enters with `FOK` orders when top-of-book `imbalance()` exceeds a threshold and exits after a holding period.

### 3. Multithreading Architecture
A single order book is inherently sequential, so matching itself is single-threaded with zero locks on the hot path. Concurrency is provided in two places:
* **`run_pipeline`**: Decouples I/O and CSV parsing onto a producer `std::jthread` connected to the engine thread via a cache-line-padded lock-free `SpscRing<MarketEvent>` (preserving exact event order).
* **`run_parallel`**: Runs independent backtests (parameter sweeps / multiple strategies) across a `std::jthread` worker pool sharing read-only `MarketEvent` data, with each job owning its own `Engine`, `PoolResource`, and `Strategy`.
* **Python GIL Release**: `lle.run` and `lle.run_parallel` release the GIL (`py::gil_scoped_release`) while C++ executes.

---

## Quick Start

### Build with CMake (C++20, CMake 3.20+)
```bash
pip install numpy pybind11
cmake -S . -B build -DPython_EXECUTABLE=$(which python3)
cmake --build build -j
ctest --test-dir build --output-on-failure

./build/backtest                     # built-in strategies on synthetic data
./build/analysis                     # strategy comparison & execution cost analysis
./build/bench                        # throughput, latency, memory, CPU, threading
PYTHONPATH=build python3 python/run_example.py
```
* C++ only: add `-DBT_PYTHON=OFF`.
* Sanitizers: add `-DBT_SANITIZE=address` or `-DBT_SANITIZE=thread`.

### Direct Compilation (without CMake)
```bash
clang++ -std=c++20 -O3 -Iinclude src/engine.cpp src/data.cpp tests/test_engine.cpp -o test_engine && ./test_engine
clang++ -std=c++20 -O3 -Iinclude src/engine.cpp src/data.cpp apps/backtest.cpp -o backtest && ./backtest
clang++ -std=c++20 -O3 -Iinclude src/engine.cpp src/data.cpp apps/analysis.cpp -o analysis && ./analysis
clang++ -std=c++20 -O3 -Iinclude src/engine.cpp src/data.cpp bench/bench.cpp -o bench && ./bench
```

---

## Performance Breakdown

Measured on **2,000,000 synthetic L3 events** (`-O3`, Apple Clang 21.0.0, `arm64-apple-darwin`, 10 hardware threads). See [`REPORT.md`](REPORT.md) for full details, strategy comparisons, and execution cost tables.

### 1. Memory Pool Optimization (`heap` vs. `PoolResource`)
| Component | Before (Heap) | After (`PoolResource`) | Gain |
|---|---:|---:|---|
| **OrderBook only** | 12.53 M events/s (1,537,779 allocs) | **17.83 M events/s** (13 allocs, 192 KB) | **+42.3%** throughput, **99.999%** fewer allocs |
| **Full Engine (`maker`)** | 8.51 M events/s (1,545,131 allocs) | **10.86 M events/s** (7,365 allocs) | **+27.6%** throughput, **99.5%** fewer allocs |

### 2. Full-Engine Single-Thread Throughput
| Strategy | Throughput |
|---|---:|
| `MarketMaker` | **10.86 M events/s** |
| `Momentum` | **11.08 M events/s** |
| `MeanReversion` | **11.00 M events/s** |
| `Imbalance` | **9.79 M events/s** |

### 3. Per-Event Latency (`MarketMaker`, 2M events, includes `steady_clock` overhead)
| P50 | P95 | P99 | P99.9 | Max |
|---:|---:|---:|---:|---:|
| **83 ns** | **166 ns** | **208 ns** | **375 ns** | 98,125 ns |

### 4. Memory Consumption
* **Peak Process RSS**: **97.5 MB** (mostly the 2M-element `MarketEvent` input vector).
* **OrderBook Pool**: **192 KB** reserved across three 64 KB chunks.

### 5. Multithreaded Pipeline & Parallel Sweep Scaling
* **CSV Parse + Simulate**: `4.66 M events/s` (single-threaded `run_stream`) vs. **`5.24 M events/s`** (two-threaded `run_pipeline` via `SpscRing`, **+12.4%**).
* **8-Backtest Parameter Sweep (`run_parallel`, 8 × 2M events)**:

| Threads | Wall Time | Speedup | CPU Utilization |
|---:|---:|---:|---:|
| 1 | 1.723 s | 1.00x | 98% |
| 2 | 0.807 s | 2.14x | 198% |
| 4 | 0.491 s | 3.51x | 374% |
| 8 | **0.306 s** | **5.64x** | **603%** |

---

## Data & Limitations

* **Synthetic vs. Real Data**: Built-in `bt::generate` produces deterministic synthetic L3 data, so strategy PnL on synthetic runs does not reflect real markets. Real data can be loaded via CSV (`ts_ns,type(A|R|T),order_id,side(B|S),price_ticks,qty`) or converted from LOBSTER message files using [`python/lobster_convert.py`](python/lobster_convert.py).
* **Model Assumptions**: Simulated orders do not alter historical participant behavior; impact and latency parameters are configurable placeholders; single instrument per `Engine` (no auctions, halts, hidden orders, or self-trade prevention); only `OrderBook` allocations use `PoolResource` (engine queues, order tracking, and fill logs use the standard heap).
