# High-Performance C++20 Matching Engine & Avellaneda-Stoikov Market Making

A limit order book matching engine (two implementations, benchmarked against each other) and an Avellaneda-Stoikov market-making simulation, in C++20.

[![CI](https://github.com/P-RH/hft-matching-engine-and-market-maker/actions/workflows/ci.yml/badge.svg)](https://github.com/P-RH/hft-matching-engine-and-market-maker/actions/workflows/ci.yml)

---

## Architecture Overview

```
                               +-------------------------------------+
                               |          Trading Strategy           |
                               |  Avellaneda-Stoikov / Naive Quoter  |
                               +------------------+------------------+
                                                  | Quotes & Orders
                                                  v
+------------------------------------------------------------------------------------+
|                         C++20 Matching Engine Core                                 |
|                                                                                    |
|   +------------------------------------+   +------------------------------------+  |
|   |       MapOrderBook (Baseline)      |   |      FastOrderBook (Optimized)     |  |
|   |  - std::map<Price, Level>          |   |  - Chunked Flat Ladder (64K Segs)  |  |
|   |  - std::list<Order> (Heap node)    |   |  - Intrusive Doubly-Linked FIFO    |  |
|   |  - std::unordered_map<Id, Iter>    |   |  - Contiguous MemoryPool (Slab)    |  |
|   |  - Pointer-chasing node allocs     |   |  - Flat Open-Addressing Hash Map   |  |
|   +------------------------------------+   +------------------------------------+  |
|                                                                                    |
|                  Price-Time Priority (FIFO) & Match Pipeline                       |
|          [LIMIT] [MARKET (Sweep)] [IOC (Immediate/Cancel)] [CANCEL O(1)]           |
+------------------------------------------------------------------------------------+
                                                  | Execution Reports
                                                  v
                               +-------------------------------------+
                               |         Simulation Engine           |
                               |  Poisson Arrivals & Brownian Motion |
                               +-------------------------------------+
```

> **Current state:** the diagram shows the intended design. Today the market-making simulation (Part 2) runs on its own fill model and does not send orders to the matching engine; routing its quotes through `FastOrderBook` is planned.

---

## Part 1: Matching Engine & Benchmark

### 1. Features
- **Price-Time Priority (FIFO)**: Strict time priority within identical price levels.
- **Order Types**:
  - `LIMIT`: Matches resting liquidity if crossing; remainder rests in book.
  - `MARKET`: Aggressively sweeps opposite side; unfulfilled remainder cancelled.
  - `IOC` (Immediate-or-Cancel): Matches eligible resting depth up to limit price; unfulfilled remainder cancelled immediately without resting.
  - `CANCEL`: $O(1)$ order lookup and queue removal from anywhere in the price level.
- **Matching Pipeline**: Partial fills, multi-level crossing ("walking the book"), queue priority preservation for partially filled maker orders.
- **Execution reports**: `OrderResult` carries the exact executed notional (sum of price x quantity) and the average fill price as a `double`, so 3 @ 100 + 1 @ 101 reports 100.25, not a truncated 100.
- **Input validation** (identical in both books):
  - Order id `0` is reserved and rejected (it is the empty-slot marker of the flat hash map).
  - **Order ids must be strictly increasing within a session** (from construction or `clear()`). An id at or below the last accepted one is rejected, so ids are never reused, even after the order filled or was cancelled. This is how exchange-assigned order reference numbers behave (for example NASDAQ ITCH); a gateway receiving arbitrary client order ids would map them to such numbers. It costs one comparison and no memory, where remembering every id ever seen would grow without bound. A rejected order does not use up its id.
  - Every book has a `PriceBand` (default `[1, 1,048,575]` ticks). `LIMIT` and `IOC` orders priced outside it are rejected, like an exchange's price collars. `MARKET` orders are unaffected.

### 2. Implementation Differences
| Component | Baseline (`MapOrderBook`) | Optimized (`FastOrderBook`) | Notes |
|---|---|---|---|
| **Order Memory** | Heap node per order (`std::list`) | `MemoryPool<Order>` slab allocator | No per-order `malloc`/`free` for resting orders. |
| **Fill reports** | Reused per-book buffer | Reused per-book buffer | `OrderResult::trades` is a `std::span` into a buffer the book owns and reserves up front, valid until the next call on that book. It only grows when one order fills against more resting orders than any order before it. A test counts heap allocations and checks `FastOrderBook` makes **none** over 200,000 mixed messages after warm-up. |
| **FIFO Queue** | `std::list<Order>` | Intrusive doubly-linked pointers on `Order` | $O(1)$ unlink on cancel from anywhere in the queue. |
| **Price Levels** | Red-black tree (`std::map`), $O(\log L)$ | Flat ladder indexed by `price - band.minPrice`, in 64K-level chunks allocated on first use, plus a two-sided occupancy bitmap | Level lookup is $O(1)$. Active levels are also kept in a best-first linked list; a **new** level is linked next to its nearest better neighbour, which a hierarchical bitmap (`LevelBitmap`, one bit per tick, 64-way summary words, `ctz`/`clz` to descend) finds in $O(\log_{64} N)$: 4 word reads for the default band, whatever the number of active levels. Memory: about 3 MB per touched ladder chunk plus 128 KB of bitmap per side for the default band; bands wider than $2^{28}$ ticks are refused. |
| **Order ID Lookup** | `std::unordered_map` | Open-addressing hash table, linear probing | Contiguous slots, no per-entry allocation. |

The trade listener (`setTradeListener`) is a `std::function`: one indirect call per fill, no allocation per call.

### 3. Benchmark Methodology
`make benchmark` runs three scenarios through both books. The two workloads are 3,000,000 messages each (60% limit, 25% cancel, 10% market, 5% IOC):

- **Near-touch flow.** New limits land 1-10 ticks from a mid that moves about 2 ticks per message. The book stays thin (about 55 resting orders on average).
- **Deep book.** Limit distance from mid is drawn from an exponential distribution with a 400-tick mean (capped at 50,000), and the resting order count is capped at 200,000 (above it, a limit becomes a cancel). About 100,000 orders rest on average, over thousands of levels, so new levels regularly open far behind the best price.
- **Worst-case level insert.** 20,000 bid and 20,000 ask levels, each opened one tick behind every existing level. This isolates the cost of opening a level.

For every workload:

- **Cancels only target live orders.** The workload is generated by replaying it through a reference book, so every cancel names an order that is resting at that moment. The benchmark checks this (0 rejected cancels) and checks that both books return identical statuses for every message before timing anything.
- **Throughput** is measured with no per-operation timer reads, 5 repetitions per book after a warm-up run, alternating which book goes first. It is reported as the median, mean ± standard deviation, coefficient of variation (CV) and [min, max]. The speedup is computed per repetition (Fast / Map from the same repetition) and reported as the median with its range.
- **Per-operation latency** uses the CPU's cycle counter (`rdtscp` on x86, `cntvct_el0` on ARM; see `include/Timing.hpp`), calibrated against `steady_clock`. The benchmark prints the counter's tick length and the median cost of reading it twice, and subtracts that cost from every sample. Any percentile within 4 ticks of zero is marked `*`, meaning it is at the timer's resolution floor and is not a real measurement.
- **Batched latency** times groups of 32 consecutive operations with one pair of counter reads and reports the per-operation mean of each group. This stays meaningful on coarse timers: on Apple Silicon `cntvct_el0` ticks at 24 MHz (41.7 ns), which is longer than a typical operation, so single-operation percentiles there are quantised to whole ticks and only the batched figures should be compared.
- Latency passes are repeated 3 times per book (alternating order). Each percentile is the median across the 3 runs, with the [min, max] in the raw output.

### 4. Benchmark Results
Measured on a shared cloud VM (Intel Xeon @ 2.10 GHz, 4 vCPU, Linux), g++ 13.3, `-O3 -march=native`, no CPU pinning. Expect different absolute numbers on other machines; the ratios are the more portable result. Run-to-run noise on this VM is substantial (CV up to about 10% within one run of the benchmark, more between separate runs), so differences of less than about 15% should not be read as real.

**Throughput (Mops/s, median of 5; CV in brackets)**

| Scenario | `MapOrderBook` | `FastOrderBook` | Fast / Map (paired, median [range]) |
|---|---|---|---|
| Near-touch flow | 13.25 (0.2%) | 22.29 (11.2%) | **1.68x** [1.66, 2.04] |
| Deep book | 2.80 (5.7%) | 8.59 (9.8%) | **3.07x** [3.05, 3.43] |
| Worst-case level insert, ns per insert | 106.6 | 93.3 | 1.14x |

**Latency, deep book (ns, median of 3 runs)**

| Metric | `MapOrderBook` | `FastOrderBook` | Map / Fast |
|---|---|---|---|
| Per-op p50 | 229.6 | 107.8 | 2.13x |
| Per-op p90 | 860.9 | 293.9 | 2.93x |
| Per-op p99 | 1535.7 | 550.4 | 2.79x |
| Per-op p99.9 | 2661.7 | 879.1 | 3.03x |
| Batch-of-32 mean per op, p50 | 265.4 | 74.1 | 3.58x |
| Batch-of-32 mean per op, p99 | 946.4 | 136.1 | 6.95x |

**Latency, near-touch flow (ns, median of 3 runs)**

| Metric | `MapOrderBook` | `FastOrderBook` | Map / Fast |
|---|---|---|---|
| Per-op p50 | 73.9 | 45.2 | 1.63x |
| Per-op p90 | 126.1 | 127.8 | 0.99x |
| Per-op p99 | 219.1 | 283.5 | 0.77x |
| Per-op p99.9 | 378.3 | 466.1 | 0.81x |
| Batch-of-32 mean per op, p50 | 72.6 | 43.8 | 1.66x |
| Batch-of-32 mean per op, p99 | 104.0 | 80.2 | 1.30x |

On this machine the TSC tick is 0.44 ns and a back-to-back pair of reads costs 16.5 ns, which is subtracted. `rdtscp` also waits for earlier instructions to finish, so per-op figures include some serialisation cost. On the thin near-touch book the Fast book is faster at the median and on average, but its per-op tail (p99, p99.9) is no better than the map's; the batched figures, which are less distorted by the timer, still favour it at p99. Rare maxima of 1-2 ms in the Fast book are the first touch of a ladder chunk (65,536 levels initialised at once) and VM scheduling noise.

**Before and after this round of changes** (same machine and benchmark, previous `main` vs now, separate runs):

| | Before | After |
|---|---|---|
| Fast, worst-case level insert | 13,711 ns/insert | **93 ns/insert** (147x faster; was 115x slower than `std::map`, now on par) |
| Fast, deep book throughput | 6.31 Mops/s | 8.59 Mops/s |
| Fast, near-touch throughput | 14.71 Mops/s | 22.29 Mops/s |
| Map, deep book throughput | 2.39 Mops/s | 2.80 Mops/s |
| Map, near-touch throughput | 10.31 Mops/s | 13.25 Mops/s |

Both books gained from two shared changes: the duplicate-id check is now one comparison instead of a hash lookup, and fill reports no longer allocate a `std::vector` per trading order. The Fast book additionally gained the bitmap level index. The "before" run was noisier (CV up to 24%), so treat the smaller throughput gains as approximate; the level-insert result is far outside the noise.

**Known limitations.** Both workloads are synthetic; replaying real market data (for example LOBSTER or a NASDAQ ITCH sample) is still to do. The CI badge only checks that the code builds and the tests pass; CI timings are not meaningful and are not published.

---

## Part 2: Avellaneda-Stoikov Market Maker vs Naive Quoter

### 1. Mathematical Formulation
- **Mid-Price Process**: Arithmetic Brownian motion $dS_t = \sigma dW_t$.
- **Poisson Arrival Intensity**:
  $$\lambda(\delta) = A e^{-k \delta}$$
  where $\delta$ is quote distance from mid-price, $A$ is base arrival rate, $k$ is decay sensitivity.
- **Reservation (Indifference) Price**:
  $$R(s, q, t) = s - q \gamma \sigma^2 (T - t)$$
- **Optimal Quotes**:
  $$r^a(s, q, t) = R(s, q, t) + \frac{1}{2}\delta^*(t)$$
  $$r^b(s, q, t) = R(s, q, t) - \frac{1}{2}\delta^*(t)$$
  $$\delta^*(t) = \gamma \sigma^2 (T - t) + \frac{2}{\gamma}\ln\left(1 + \frac{\gamma}{k}\right)$$

### 2. A Fair Baseline
A wider spread earns more per fill, so comparing AS against a naive quoter with a much tighter spread mostly measures spread width. Following the original paper, the naive quoter here gets **the same average half-spread as AS**, computed from the AS formula over the simulated time grid ($0.707 after tick rounding for both). It also runs a sweep of naive half-spreads from $0.05 to $1.20. All strategies run on the same 500 paths with the same random numbers (common random numbers), so differences come from quoting, not luck. Both use the same ±20 inventory limit.

### 3. Monte Carlo Results (500 paths, mean ± standard error)
| Metric | Avellaneda-Stoikov | Naive, same spread | Naive, $0.05 |
|---|---|---|---|
| Mean quoted half-spread | $0.707 | $0.707 | $0.055 |
| Terminal PnL | $65.75 ± 0.34 | **$68.27 ± 0.57** | $14.52 ± 0.61 |
| Std of terminal PnL across paths | **$7.53** | $12.74 | $13.56 |
| Mean PnL / std PnL (per horizon) | **8.73** | 5.36 | 1.07 |
| Inventory std over time | **1.81 ± 0.02** | 3.65 ± 0.06 | 5.38 ± 0.07 |
| Mean \|terminal inventory\| | **3.22 ± 0.10** | 7.37 ± 0.23 | 10.19 ± 0.27 |
| Inventory range, all paths | **[-14, 12]** | [-20, 20] | [-20, 20] |
| Max drawdown, mean / p95 | **$1.69 / $3.22** | $5.75 / $13.87 | $12.68 / $28.19 |
| Fills per path | 100.6 | 96.4 | 255.2 |

Paired PnL difference, AS minus same-spread naive: **−$2.52 ± 0.44** per path.

**Reading the result.** At equal average spread, AS does *not* make more money; it makes about 4% less, a small but statistically clear difference. What it buys is risk control: it roughly halves inventory variability, PnL dispersion and terminal inventory, cuts mean drawdown by about 3x, and never hits the inventory limit. No naive spread in the sweep matches it on both PnL and inventory risk at once (see the sweep plot below). That is the result the AS model is designed to deliver, and the one the original paper reports.

"Mean PnL / std PnL" is the ensemble mean of terminal PnL divided by its standard deviation across paths. It is a per-horizon risk-adjusted return, not an annualised Sharpe ratio, because the simulated horizon $T$ has no calendar meaning. Every figure in the table is an ensemble statistic; none comes from a single path.

### 4. Assumptions and Limitations
These results hold inside a deliberately simple model:
- **No adverse selection.** Fill events are independent of the next price move, so spread capture is never punished by informed flow. Real market makers are filled disproportionately just before the price moves against them; absolute PnL here is optimistic for every strategy.
- **The strategy knows the true parameters.** AS is given the exact $\sigma$, $k$ and $A$ that generate the data. Nothing is estimated and no mis-specification is tested.
- **Terminal inventory is marked to mid** with no liquidation cost. This flatters the strategies that end with larger positions (the naive quoters).
- **Fill model.** At most one unit per side per step, no queue position, fees, rebates or latency, quote size fixed at 1.
- **The simulation does not go through the matching engine.** It uses the intensity model above, not the order books from Part 1.
- Results use `std::normal_distribution`, whose output differs between standard libraries, so numbers may differ slightly on other platforms.

---

## Visualizations

### Naive Half-Spread Sweep vs Avellaneda-Stoikov
![Spread Sweep](results/spread_sweep.png)

### Monte Carlo Ensemble Distributions (500 Paths)
![Monte Carlo Distributions](results/monte_carlo_distributions.png)

### PnL Trajectory vs Mid-Price (single path, AS vs same-spread naive)
![PnL Trajectory](results/pnl_trajectory.png)

### Inventory Dynamics & Empirical Distribution (single path)
![Inventory Distribution](results/inventory_distribution.png)

### Avellaneda-Stoikov Quote Skewing Mechanism
![Quote Skewing](results/quote_skewing.png)

---

## Quickstart

### Prerequisites
- C++20 compliant compiler (`clang++` or `g++`)
- `make`
- Python 3 with `numpy` and `matplotlib` (for visual charts)

### Commands
```bash
# 1. Build all executables
make all

# 2. Run the unit, regression and differential tests
make test

# 2b. Run the same tests under AddressSanitizer + UndefinedBehaviorSanitizer
make sanitize

# 3. Run the benchmark: near-touch, deep-book and level-insert scenarios
#    (3M orders per workload, 5 throughput and 3 latency repetitions)
make benchmark

# 4. Run the market making simulation (500 Monte Carlo paths + spread sweep)
make sim

# 5. Generate the plots in results/
make plot
```
