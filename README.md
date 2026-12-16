# High-Performance C++20 Matching Engine & Avellaneda-Stoikov Market Making

A limit order book matching engine (two implementations, benchmarked against each other) and an Avellaneda-Stoikov market maker that quotes inside that engine against simulated order flow, in C++20.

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
                               |   Order-Flow Simulation (Part 2)    |
                               | CST noise traders, informed traders |
                               +-------------------------------------+
```

> The order-flow simulation (Part 2) runs exactly this loop: simulated noise and informed traders and the market maker all send orders to `FastOrderBook`, and fills come from its matching. The simpler closed-form simulator (Part 3) is kept as a baseline and does not use the book.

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

## Part 2: Market Making Inside the Matching Engine

Part 3 below scores quotes with a closed-form fill formula. This part does it the realistic way. The market maker's quotes are ordinary resting limit orders in `FastOrderBook`, and simulated traders send orders into the same book. A quote is filled only when someone actually trades against it, after the orders queued ahead of it at that price. Code: `include/OrderFlowSimulation.hpp`, `src/OrderFlowSimulation.cpp`, `sim/run_orderflow_simulation.cpp`.

### 1. The simulated market
Everything is event-driven, in continuous time. One time unit is a minute.

| Participant | What it does | Source of the numbers |
|---|---|---|
| **Fair value** $V_t$ | Hidden arithmetic random walk, 0.5 ticks/√min. Nobody in the book sees it except informed traders. | Chosen (see *Assumptions*) |
| **Noise traders** | Poisson limit orders placed $i = 1..10$ ticks from the opposite best quote at rate $\lambda(i) = 1.92 / i^{0.52}$ per side; Poisson market orders at $\mu = 0.94$ per side; each resting order cancels at rate $\theta(i)$ = 0.71, 0.81, 0.68, 0.56, 0.47 (then 0.47). Unit order size. | Cont, Stoikov & Talreja (2010), *A stochastic model for order book dynamics*, Table 2 |
| **Informed traders** | Poisson arrivals (2/min). Each one compares the book with $V$ and sends a 1-lot IOC only if the best quote is at least 0.5 tick on the wrong side of $V$. They create adverse selection, and they pull the mid back towards $V$ (price discovery). | Chosen |
| **Market maker** | Every 0.1 min it reads the book *excluding its own orders*, computes quotes, and keeps any order already at the target price (which keeps its queue position). It cancels stale ones and posts post-only orders of 2 lots. It never sees $V$. It gets a 0.2 tick/lot maker rebate. At the close it flattens its inventory with one market order into the book and pays a 0.3 tick/lot taker fee. | Fees: typical US equities maker-taker schedule at a 1 cent tick |

Each session is 390 minutes after a 30 minute burn-in. Background arrivals, cancellation times and the fair-value path come from separate random streams keyed by the path seed. Two strategies run on the same seed therefore face the same exogenous flow (common random numbers), and their books then diverge naturally once their own orders change the book.

### 2. Protocol: nothing is tuned on the paths it is scored on
1. **Calibration set** (100 paths, seeds disjoint from the test set). The simulator runs with background flow only. It checks market quality, estimates $\sigma$ from 1-minute changes of the *observed* mid, and fits AS's $\lambda(\delta) = A e^{-k\delta}$ from trade prints: for a hypothetical quote $\delta$ ticks from mid, how often a print reaches it (censored exponential MLE, then a log-linear fit). The strategy is never given the true parameters.
2. **Strategy set-up, still on the calibration set.** The simulator picks AS's $\gamma$ from a grid by mean liquidated PnL, which gives $\gamma = 0.1$. It then picks the naive quoter's half-spread parameter so that its *realised* quoted spread is closest to AS's. Tick rounding means the best match is 1.63 vs 1.74 ticks, so the naive quoter is slightly tighter.
3. **Test set** (500 fresh paths). AS and the matched naive quoter are scored. Every figure is an ensemble statistic.
4. **Sensitivity** (200 test paths per row). Each row changes one market assumption or one strategy input while everything from steps 1 and 2 stays frozen.

### 3. Does the simulated book look like a market?
Calibration set, background flow only (`results/orderflow/calibration_market_stats.csv`):

| Statistic | Pure CST noise flow | Base market (+ fair value, informed) | Check |
|---|---|---|---|
| Mean spread | 1.35 ticks | 1.52 ticks | 1-3 ticks: large-tick stock ✓ |
| Spread = 1 tick | 75% of the time | 66% | > 50% ✓ |
| Crossed / one-sided book | 0% / 0% | 0% / 0% | ✓ |
| Mean depth, best to best+4 (lots) | 2.13, 1.63, 1.60, 1.61, 1.60 | 1.97, 1.54, 1.57, 1.59, 1.56 | thin at the touch, flat behind |
| Lag-1 autocorrelation of trade-price changes | −0.32 | −0.35 | negative: bid-ask bounce ✓ |
| Mid volatility | 1.05 ticks/√min | 1.26 ticks/√min | |
| std(mid − V) | (no V) | 2.1 ticks | mid tracks fair value ✓ |
| Informed share of traded volume | 0% | 31% | 10-50% ✓ |

`make test` also checks the event machinery directly. With market orders switched off nothing trades, so the mean number of resting orders must equal arrival rate × mean lifetime (Little's law): 32.6 simulated vs 32.8 predicted.

Estimated from the calibration set and handed to AS: $\sigma$ = 1.26 ticks/√min, $A$ = 0.70/min, $k$ = 0.86/tick.

![Fill intensity calibration](results/orderflow/fill_intensity.png)

### 4. Results on the test set (500 paths, mean ± standard error)
Money is in **ticks × lots**, i.e. one lot moving one tick. That unit doesn't depend on how many shares CST's "average order size" stands for.

| Metric | Avellaneda-Stoikov | Naive, same spread |
|---|---|---|
| Quoted half-spread | 1.74 ticks | 1.63 ticks |
| **PnL after liquidation** | **16.0 ± 0.9** | −2.4 ± 2.5 |
| Std of PnL across paths | **20.4** | 55.5 |
| Mean / std of PnL (per session) | **0.79** | −0.04 |
| PnL marked to mid (no liquidation) | 21.4 ± 0.9 | 12.2 ± 2.3 |
| Liquidation cost (spread, impact, taker fee) | 5.4 ± 0.3 | 14.6 ± 0.6 |
| Fills per session (all 1 lot) | 48.6 | 44.9 |
| Fills that left part of the quote resting | 90% | 88% |
| Inventory std over the session | **1.21 lots** | 2.77 lots |
| \|Terminal inventory\| | **2.6 lots** | 4.9 lots |
| Max drawdown | **25.3** | 84.0 |
| Edge at fill vs mid | 1.26 ticks/lot | 1.30 ticks/lot |
| Markout vs mid 1 min later | 0.76 ticks/lot | 0.89 ticks/lot |
| Markout vs mid 5 min later | 0.43 ticks/lot | 0.48 ticks/lot |
| Edge vs true fair value at fill | **0.22 ticks/lot** | 0.06 ticks/lot |
| Share of volume traded against informed takers | 31% | 34% |

Paired difference in liquidated PnL, AS minus naive: **18.4 ± 2.3** (t = 7.9). No fixed naive spread from 0.5 to 4 ticks earns more than about 4 ± 6 (`results/orderflow/naive_sweep.csv`).

![Head to head](results/orderflow/head_to_head.png)

**Reading the result.**
- **Adverse selection is real and measurable.** Both quoters capture about 1.3 ticks against the mid at the moment of the fill, but a third of that is gone a minute later and two thirds five minutes later. Against the true fair value, which the market maker never sees, the naive quoter's fills are worth almost nothing.
- **AS's edge exists only because of adverse selection.** With informed traders switched off, AS and naive earn the same (difference −2.3 ± 3.6). That matches Part 3, where fills carry no information. With informed flow, inventory builds up exactly when informed traders are trading one way. AS's inventory skew then moves both quotes in the direction they are pushing, so it acts as a crude order-flow signal. The naive quoter holds the position into the move and pays to unwind it at the close (14.6 vs 5.4).
- **About half of AS's profit is the maker rebate.** With no rebate and no fee, AS earns 9.2 ± 1.3 and naive −5.7 ± 3.7.

![AS trajectory](results/orderflow/as_trajectory.png)

### 5. Sensitivity (200 test paths per row, calibration frozen)

| Scenario | AS PnL | Naive PnL | AS − naive |
|---|---|---|---|
| Base | 18.1 ± 1.3 | 1.8 ± 3.7 | 16.3 ± 3.5 |
| No informed traders | 14.8 ± 1.3 | 17.1 ± 3.9 | −2.3 ± 3.6 |
| Informed arrivals ×2 | 16.0 ± 1.5 | −4.7 ± 4.0 | 20.7 ± 3.8 |
| **Informed order size 2** | **−13.4 ± 2.2** | −54.4 ± 3.9 | 41.0 ± 4.2 |
| Fair-value vol ×2 | 9.0 ± 2.0 | −19.2 ± 7.2 | 28.1 ± 7.1 |
| Noise limit-order rate ×0.5 (thinner book) | 68.9 ± 5.4 | −20.2 ± 8.0 | 89.1 ± 7.2 |
| Noise market-order rate ×2 | 127.0 ± 2.9 | 90.9 ± 4.7 | 36.1 ± 4.8 |
| Requote every 0.02 min (faster) | 15.4 ± 1.3 | 2.8 ± 3.5 | 12.6 ± 3.2 |
| Requote every 0.5 min (slower) | 35.9 ± 2.0 | 12.2 ± 4.3 | 23.7 ± 4.1 |
| No maker rebate, no taker fee | 9.2 ± 1.3 | −5.7 ± 3.7 | 14.9 ± 3.4 |
| Quote size 1 lot / 5 lots | 18.7 / 18.0 | 1.6 / 1.4 | ≈ 17 |
| AS given σ ×0.5 / ×2 | 10.3 / 12.7 | 1.8 | 8.5 / 10.8 |
| AS given k ×0.5 / ×2 | 2.6 / **58.4** | 1.8 | 0.7 / 56.6 |
| AS γ = 0.02 / 0.05 / **0.1** / 0.2 / 0.5 / 1 / 2 | 8.4 / 13.9 / **18.1** / 16.9 / 11.1 / 4.7 / 2.7 | 1.8 | |

![Sensitivity](results/orderflow/sensitivity.png)

What the table says:
- **The sign of the PnL depends on the informed traders.** If each informed order is 2 lots instead of 1, both strategies lose money. AS's *relative* advantage holds in every market scenario except "no informed traders", where the two are tied.
- **The AS spread from the calibrated $k$ is too wide for this book.** Telling AS that $k$ is twice its estimate (which tightens quotes towards the touch) triples PnL. The intensity fit counts any print at or through a price as a fill, so it ignores queue position and is not the right estimate of what a resting order experiences. This is a known gap between the AS model and a real book.
- **Queue position is worth more than freshness here.** Requoting less often earns more, because every price change sends the order to the back of the queue. Requoting faster does not reduce adverse selection, because the market maker cannot see $V$ and only learns it from the book.
- **$\gamma$ was not cherry-picked.** It was chosen on the calibration set ($\gamma$ = 0.1), and on the test set it is still the best value in the grid, with 0.2 close behind.

### 6. Assumptions and limitations
These are modelling choices, stated so they can be challenged:
- **The fair-value process and the informed traders are my choices, not estimates.** Their parameters (fair-value vol 0.5, 2 arrivals/min, 1 lot, 0.5-tick edge) were chosen after trying a few settings on the calibration set. The aim was a plausible informed share of volume (31%) and tracking error (2 ticks) while keeping the CST stylised facts. The sensitivity table shows how much the conclusions move when they change. With 2-lot informed orders, passive market making loses money.
- **CST parameters come from one stock** (Sky Perfect Communications on the Tokyo Stock Exchange). The paper does not label the unit of its rates explicitly, and I read them as per minute. All orders are one unit of "average order size".
- **Cancellation hazard is fixed at submission.** In CST $\theta(i)$ depends on the order's *current* distance from the opposite best. Here each order draws an exponential lifetime using its distance when it was placed. This keeps the background stream independent of the book state, which common random numbers need.
- **No latency or message queue.** The market maker acts instantly at each 0.1-minute requote, and its staleness comes only from the requote interval. Real HFT reacts in microseconds, but the model's adverse selection comes from information the market maker cannot see at any speed.
- **Noise traders do not react to the market maker** beyond seeing its orders in the book (they place relative to the best quotes, which may be the market maker's).
- **Single instrument, no hedging, one market maker.** There are no competing market makers, so the market maker is not undercut.
- **Liquidation** is one market order at the close into the book as it stands. If the book cannot absorb it, which happened for 20 lots in total across the 1,000 test path-sessions, the rest is valued 5 ticks beyond the last fill.
- **AS is used as published** with a finite horizon $T$ = the session. Its risk term $\gamma\sigma^2(T-t)$ therefore makes quotes wide early in the day and tight at the close. An infinite-horizon variant (Guéant, Lehalle & Fernandez-Tapia 2013) would be the natural next step.
- **Not yet compared with real data.** Replaying a LOBSTER sample to check the calibration against a real order book is the obvious next step.

---

## Part 3: Baseline: Avellaneda-Stoikov With a Closed-Form Fill Model

This is the original, much simpler simulator, kept as a baseline. It is useful because it isolates the inventory-skew effect from adverse selection and queue position.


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

## Visualizations (Part 3 baseline)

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

# 4. Market making inside the matching engine (calibration, test set, sensitivity; about 1 minute)
make orderflow
python3 scripts/plot_orderflow.py

# 5. Baseline closed-form simulation (500 Monte Carlo paths + spread sweep) and its plots
make sim
make plot
```
