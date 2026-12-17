# Low-Latency Backtesting & Execution Engine — Verification, Strategy & Performance Report

Generated from live `-O3` runs on Apple Clang 21.0.0 (`arm64-apple-darwin`, 10 hardware threads).

---

## A. Correctness Testing

All unit and integration checks in [tests/test_engine.cpp](tests/test_engine.cpp) pass (`all tests passed`):

| Test Suite | Coverage |
|---|---|
| `test_book` | `Add`, partial `Reduce` (priority preserved), `Trade` clamping, duplicate/unknown ID rejection |
| `test_order_types` | `Market` depth walk, `IOC` price protection, `FOK` all-or-nothing, `Limit` partial take + rest, slippage vs. decision mid |
| `test_buy_sell_and_partial_fills` | Taker `Sell` matching across bid levels, `PartialFill` / `Filled` / `Cancelled` `ExecReport`s, resting `Sell` partial fills |
| `test_fok_no_partial` | Verifies `FOK` with insufficient liquidity produces `0` volume, `0` fills, and a `Cancelled` report |
| `test_order_cancellation` | `Gateway::cancel` before fill vs. racing too late after fill |
| `test_queue_position` & `test_fifo_sim_orders` | L3 sequence priority against book orders and strict FIFO priority between simulated orders at the same price |
| `test_impact_and_consumption` | Liquidity consumption tracking and adverse linear market impact |
| `test_latency` & `test_latency_scheduling_and_ties` | `md_latency`, `order_latency`, `report_latency`, and market-wins-tie ordering |
| `test_risk` | Pre-trade `max_position` check including in-flight pending orders |
| `test_accounting` | Average-cost `Portfolio` long-to-short flip, `realized`, `unrealized`, `fees`, and equity invariant |
| `test_strategies` | Built-in strategies, no-look-ahead truncation invariance, `run_pipeline` and `run_parallel` equivalence |
| `test_csv` | CSV round-trip and chronological timestamp enforcement (throws on backwards timestamps) |

---

## B. Strategy Comparison

Run via [apps/analysis.cpp](apps/analysis.cpp) on **1,000,000 synthetic L3 events** (`seed=42`) under identical default execution assumptions (`md_latency=20 us`, `order_latency=50 us`, `report_latency=20 us`, `latency_jitter=10 us`, `taker_fee=0.3 bps`, `maker_fee=-0.1 bps`, `impact=0.002 ticks/unit`):

| Strategy | Orders | Fills | Volume | PnL | Fees | Slippage | Max DD | Sharpe | Max Pos |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| **Moving Average Crossover (`momentum`)** | 43 | 33 | 1,260 | **310.79** | 3.69 | 6.61 | 6.83 | 0.6831 | 20 |
| **Mean Reversion (`meanrev`)** | 200 | 224 | 3,626 | **-448.31** | 10.66 | 22.44 | 448.50 | -1.2372 | 20 |
| **Order Flow Imbalance (`imbalance`)** | 9,002 | 6,710 | 66,680 | **-344.53** | 195.94 | 341.34 | 344.55 | -4.3759 | 10 |

*Note: Synthetic data contains short trending regimes (`drift`), which favors `momentum` and penalizes `meanrev` and high-turnover `imbalance`.*

---

## C. Execution Cost Analysis

Comparing `maker`, `momentum`, `meanrev`, and `imbalance` across 5 infrastructure and liquidity regimes on the same 1M-event dataset:

### 1. Zero Transaction Costs & Zero Latency vs. Realistic Costs
| Regime | Strategy | Fills | Volume | PnL | Fees | Slippage |
|---|---|---:|---:|---:|---:|---:|
| **Zero Costs & Zero Latency** | `maker` | 533 | 2,971 | -221.78 | 0.00 | -40.73 |
| | `momentum` | 33 | 1,260 | 314.49 | 0.00 | 6.61 |
| | `meanrev` | 207 | 3,468 | -423.40 | 0.00 | 27.42 |
| | `imbalance` | 7,075 | 70,400 | -146.35 | 0.00 | 365.20 |
| **Realistic Costs & Impact** | `maker` | 1,832 | 11,114 | -504.29 | -10.89 | -152.31 |
| | `momentum` | 33 | 1,260 | 310.79 | 3.69 | 6.61 |
| | `meanrev` | 224 | 3,626 | -448.31 | 10.66 | 22.44 |
| | `imbalance` | 6,710 | 66,680 | -344.53 | 195.94 | 341.34 |

*High-frequency `imbalance` loses **198.18** in PnL primarily from `195.94` in taker fees, whereas low-turnover `momentum` loses only **3.70**.*

### 2. Fixed Latency (50 us vs. 500 us) & Variable Latency (50 us + 200 us Jitter)
| Regime | Strategy | Fills | Volume | PnL | Max Pos |
|---|---|---:|---:|---:|---:|
| **Fixed 50 us (0 jitter)** | `maker` | 1,824 | 11,035 | -505.22 | 65 |
| | `momentum` | 33 | 1,260 | 310.79 | 20 |
| | `imbalance` | 6,743 | 67,040 | -346.21 | 10 |
| **Fixed 500 us (0 jitter)** | `maker` | 1,063 | 6,012 | -787.47 | 100 |
| | `momentum` | 34 | 1,260 | 310.44 | 20 |
| | `imbalance` | 4,604 | 45,750 | -227.25 | 10 |
| **Variable (50 us + 200 us jitter)** | `maker` | 1,538 | 9,042 | -565.35 | 73 |
| | `momentum` | 33 | 1,260 | 310.70 | 20 |
| | `imbalance` | 6,180 | 61,380 | -318.20 | 10 |

*Increasing latency from 50 us to 500 us severely hurts `maker` (adverse selection: PnL drops from -505.22 to -787.47, max inventory grows from 65 to 100) and cuts `imbalance` fill rate by ~32%.*

### 3. Market Liquidity (0.25x Thin vs. 1.0x Normal vs. 4.0x Deep)
| Liquidity | Strategy | Orders | Fills | Volume | PnL |
|---|---|---:|---:|---:|---:|
| **Thin (0.25x)** | `maker` | 127 | 399 | 1,227 | 131.90 |
| | `momentum` | 1,609 | 2 | 6 | 12.55 |
| | `imbalance` | 22,046 | 3 | 20 | -0.30 |
| **Normal (1.0x)** | `maker` | 3,083 | 1,832 | 11,114 | -504.29 |
| | `momentum` | 43 | 33 | 1,260 | 310.79 |
| | `imbalance` | 9,002 | 6,710 | 66,680 | -344.53 |
| **Deep (4.0x)** | `maker` | 3,130 | 1,314 | 11,462 | -529.09 |
| | `momentum` | 32 | 32 | 1,260 | 311.01 |
| | `imbalance` | 7,413 | 6,860 | 68,500 | -325.66 |

*In thin liquidity, `imbalance`'s FOK orders are repeatedly rejected (22,046 orders -> 3 fills) because top-of-book depth is smaller than the order size.*

---

## D. Performance Engineering Report

Measured via [bench/bench.cpp](bench/bench.cpp) on **2,000,000 events** (`-O3`, 10 hardware threads):

### 1. Before-and-After Optimization (`std::pmr::new_delete_resource` vs. `PoolResource`)
| Benchmark | Before (Heap) | After (`PoolResource`) | Improvement |
|---|---:|---:|---|
| **Book only** | 12.53 M events/s (1,537,779 allocs) | **17.83 M events/s** (13 allocs, 192 KB) | **+42.3%** throughput, **99.999%** fewer allocs |
| **Full engine (`maker`)** | 8.51 M events/s (1,545,131 allocs) | **10.86 M events/s** (7,365 allocs) | **+27.6%** throughput, **99.5%** fewer allocs |

### 2. Full-Engine Throughput (Single Thread, Pooled)
| Strategy | Throughput |
|---|---:|
| `maker` | **10.86 M events/s** |
| `momentum` | **11.08 M events/s** |
| `meanrev` | **11.00 M events/s** |
| `imbalance` | **9.79 M events/s** |

### 3. Per-Event Processing Latency (`maker`, 2M events, includes `steady_clock` overhead)
| Percentile | Latency |
|---|---:|
| **P50** | **83 ns** |
| **P95** | **166 ns** |
| **P99** | **208 ns** |
| **P99.9** | **375 ns** |
| **Max** | 98,125 ns |

### 4. Memory Consumption
* **Peak Process RSS**: **97.5 MB** (dominated by the 2M-element `MarketEvent` input vector).
* **Order Book Pool**: **192 KB** reserved across three 64 KB chunks.

### 5. Single-Threaded vs. Multithreaded Performance & CPU Utilization
* **CSV Streaming Pipeline (`run_stream` vs. `run_pipeline` via `SpscRing`)**:
  * Single-threaded: **4.66 M events/s**
  * Two-threaded pipeline: **5.24 M events/s** (**+12.4%**)
* **8-Backtest Parallel Sweep (`run_parallel`, 8 × 2M events)**:

| Threads | Wall Time | Speedup | CPU Utilization |
|---:|---:|---:|---:|
| 1 | 1.723 s | 1.00x | 98% |
| 2 | 0.807 s | 2.14x | 198% |
| 4 | 0.491 s | 3.51x | 374% |
| 8 | **0.306 s** | **5.64x** | **603%** |
