# High-Performance C++20 Matching Engine & Avellaneda-Stoikov Market Making

An ultra-low-latency limit order book matching engine and quantitative market-making simulation platform implemented in modern C++20.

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

---

## Part 1: Matching Engine & Benchmark

### 1. Features
- **Price-Time Priority (FIFO)**: Strict time priority within identical price levels.
- **Order Types**:
  - `LIMIT`: Matches resting liquidity if crossing; remainder rests in book.
  - `MARKET`: Aggressively sweeps opposite side; unfulfilled remainder cancelled.
  - `IOC` (Immediate-or-Cancel): Matches eligible resting depth up to limit price; unfulfilled remainder cancelled immediately without resting.
  - `CANCEL`: $O(1)$ order lookup and instantaneous queue removal from anywhere in the price level.
- **Matching Pipeline**: Partial fills, multi-level crossing ("walking the book"), queue priority preservation for partially filled maker orders, zero dynamic allocation on the critical path.

### 2. Low-Latency Optimization
| Component | Baseline (`MapOrderBook`) | Optimized (`FastOrderBook`) | Architectural Advantage |
|---|---|---|---|
| **Order Memory** | Heap `new` / `delete` per order | Contiguous `MemoryPool<Order>` slab allocator | Zero OS `malloc`/`free` calls during trading; 1-2 ns allocation. |
| **FIFO Queue** | `std::list<Order>` (node-allocated) | Intrusive doubly-linked pointers on `Order` | Zero wrapper allocation; $O(1)$ unlink on cancel from anywhere. |
| **Price Levels** | Red-Black Tree (`std::map`) | Chunked Segmented Price Ladder ($O(1)$ direct indexed) | Eliminates tree rebalancing, node allocations, and cache misses. |
| **Order ID Lookup** | `std::unordered_map` | Flat Open-Addressing Hash Table with Linear Probing | Cache-line contiguous layout; loads 4-8 slots per L1 cache line fetch. |

### 3. Replay Benchmark Results (3,000,000 Synthetic Orders)
Replaying 3,000,000 orders (60% LIMIT, 25% CANCEL, 10% MARKET, 5% IOC) on Apple M-series hardware:

| Metric | Baseline (`MapOrderBook`) | Optimized (`FastOrderBook`) | Improvement |
|---|---|---|---|
| **Throughput** | **13.38 Mops/sec** | **23.22 Mops/sec** | **1.74x Faster (+73.5%)** |
| **Mean Latency** | 60.3 ns | **28.7 ns** | **52.4% Latency Drop** |
| **p50 (Median)** | 42.0 ns | **41.0 ns** | 2.4% Drop |
| **p90 Latency** | 125.0 ns | **42.0 ns** | **66.4% Latency Drop** |
| **p99 Latency** | 209.0 ns | **125.0 ns** | **40.2% Latency Drop** |
| **p99.9 Tail Latency** | 333.0 ns | **167.0 ns** | **49.8% Latency Drop** |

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

### 2. Monte Carlo Comparison (100 Paths Ensemble)
| Strategy Metric | Avellaneda-Stoikov | Naive Fixed-Spread | Advantage |
|---|---|---|---|
| **Mean Final PnL** | **$66.48** | $13.36 | **+$53.11 (+397%)** |
| **Mean Sharpe Ratio** | **8.89** | 1.24 | **+7.65x Sharpe** |
| **Inventory Volatility ($\sigma_q$)** | **1.81** | 5.48 | **67.0% Lower Inventory Risk** |
| **Inventory Range** | **[-4, 4]** | [-20, 2] | Strict mean reversion |
| **Max Drawdown (Single Path)** | **$1.43** | $15.19 | **10.6x Lower Drawdown** |

---

## Visualizations

### PnL Trajectory vs Mid-Price
![PnL Trajectory](results/pnl_trajectory.png)

### Inventory Dynamics & Empirical Distribution
![Inventory Distribution](results/inventory_distribution.png)

### Avellaneda-Stoikov Quote Skewing Mechanism
![Quote Skewing](results/quote_skewing.png)

### Monte Carlo Ensemble Distributions (100 Paths)
![Monte Carlo Distributions](results/monte_carlo_distributions.png)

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

# 2. Run matching engine unit test suite (100% pass)
make test

# 3. Run multi-million order throughput & latency benchmark
make benchmark

# 4. Run market making simulation & Monte Carlo comparison
make sim

# 5. Generate high-resolution plots
make plot
```
