#pragma once

// Agent-based order-flow simulation on top of the real matching engine.
//
// Instead of drawing fills from a formula, this simulator sends a stream of
// orders from three kinds of participants into a FastOrderBook and lets the
// book do the matching:
//
//   * Noise traders (Cont, Stoikov & Talreja 2010, "A stochastic model for
//     order book dynamics", Operations Research 58(3)): Poisson limit orders
//     placed i ticks from the opposite best quote, Poisson market orders, and
//     per-order cancellations.
//   * Informed traders: Poisson arrivals that see a latent fair value V and
//     send an IOC order only when the book is mispriced relative to V. They
//     are the source of adverse selection and of price discovery.
//   * Optionally one market maker (any IMarketMaker) whose quotes are ordinary
//     resting limit orders: it waits in the FIFO queue, can be partially
//     filled, and only trades when someone crosses its price.
//
// Time unit is one minute, because the CST parameter estimates are per minute.
// Prices inside the simulator are integer ticks; the market maker interface
// works in dollars (ticks * tickSize).

#include "FastOrderBook.hpp"
#include "MarketMaker.hpp"
#include <cmath>
#include <cstdint>
#include <optional>
#include <random>
#include <vector>

namespace lob {

// Portable random number helpers. std::normal_distribution and friends are
// implementation-defined, so results would differ between libstdc++ and
// libc++; these give bit-identical streams everywhere.
class SimRng {
public:
    explicit SimRng(uint64_t seed) : eng_(seed) {}
    // Uniform in [0, 1).
    double uniform() { return static_cast<double>(eng_() >> 11) * 0x1.0p-53; }
    // Exponential with the given rate (mean 1 / rate).
    double exponential(double rate) { return -std::log1p(-uniform()) / rate; }
    // Standard normal (Box-Muller, one draw per call).
    double normal();

private:
    std::mt19937_64 eng_;
};

struct OrderFlowConfig {
    // ---- Session -------------------------------------------------------
    double burnIn{30.0};          // minutes of flow before measurement starts (book reaches steady state)
    double sessionLength{390.0};  // measured minutes (one 6.5 hour trading day)
    double sampleInterval{0.1};   // fair-value update and observation grid (minutes)
    double tickSize{0.01};        // dollars per tick
    Price initialPriceTicks{10000};

    // ---- Latent fair value: arithmetic random walk in ticks ---------------
    double fairValueVolTicks{0.5}; // ticks per sqrt(minute)

    // ---- Noise traders (CST 2010, Table 2 estimates, per minute) ----------
    // limitRate[i-1]: rate of limit orders per side placed i ticks from the
    // opposite best quote. Power-law fit lambda(i) = 1.92 / i^0.52.
    std::vector<double> limitRate{};
    // cancelRate[i-1]: per-order cancellation rate for an order placed at
    // distance i. CST estimates for i = 1..5, theta(5) beyond.
    std::vector<double> cancelRate{};
    double marketOrderRate{0.94}; // per side
    Quantity noiseOrderSize{1};   // CST measures size in units of the average limit order

    // ---- Informed traders ----------------------------------------------
    double informedRate{2.0};       // arrivals per minute (they trade only if the book is mispriced)
    Quantity informedSize{1};
    double informedEdgeTicks{0.5};  // minimum |V - price| they require to trade

    // ---- Market maker execution ----------------------------------------
    double requoteInterval{0.1};    // minutes between quote updates (reaction time)
    Quantity quoteSize{2};          // lots per side; > 1 makes partial fills possible
    // Exchange fees in ticks per lot. Defaults correspond to a typical US
    // equities maker-taker schedule at a 1 cent tick: $0.0020/share rebate for
    // resting liquidity, $0.0030/share fee for taking it (the Reg NMS cap).
    double makerRebateTicks{0.2};
    double takerFeeTicks{0.3};

    OrderFlowConfig();
    // The background-only rates exactly as in CST, before our additions.
    static std::vector<double> cstLimitRates(size_t levels = 10);
    static std::vector<double> cstCancelRates(size_t levels = 10);

    [[nodiscard]] double endTime() const noexcept { return burnIn + sessionLength; }
};

// One observation on the sampling grid.
struct MarketSample {
    double t{0.0};
    double fairTicks{0.0};
    double midTicks{0.0};        // (best bid + best ask) / 2, or last valid
    double spreadTicks{0.0};     // 0 when one side is empty
    Quantity bidDepth[5]{};      // volume at best bid - k, k = 0..4
    Quantity askDepth[5]{};      // volume at best ask + k
    size_t restingOrders{0};     // all orders in the book
    bool crossed{false};
    bool oneSided{false};
    // Market maker state at this time (zero without a market maker).
    int64_t mmInventory{0};
    double mmPnLMid{0.0};        // cash + inventory * mid, dollars
    Price mmBid{0};              // market maker's best resting bid (0 if none)
    Price mmAsk{0};              // market maker's best resting ask (0 if none)
};

enum class Agent : uint8_t { Noise = 0, Informed = 1, MarketMaker = 2 };

struct TradeRecord {
    double t;
    Price price;
    Quantity qty;
    Side takerSide;
    Agent taker;
    Agent maker;
};

struct MMFill {
    double t;
    Side side;          // side of the market maker (BUY = it bought)
    Price price;        // ticks
    Quantity qty;
    Agent counterparty;
    bool partial;       // the resting quote was only partly filled
    double midTicks;    // mid just before the fill
    double fairTicks;   // fair value at the fill
};

struct MMPathResult {
    bool active{false};
    double pnlMarkToMid{0.0};      // cash + q_T * mid_T (dollars), after rebates
    double pnlMarkToFair{0.0};     // cash + q_T * V_T
    double pnlLiquidated{0.0};     // after flattening q_T with a market order into the book
    double liquidationCost{0.0};   // pnlMarkToMid - pnlLiquidated (spread, impact and taker fee)
    double netFees{0.0};           // fees paid minus rebates received over the session, dollars
    int64_t terminalInventory{0};  // before liquidation
    int64_t unliquidated{0};       // left over if the book was too thin (normally 0)
    double inventoryStdDev{0.0};
    int64_t minInventory{0};
    int64_t maxInventory{0};
    double maxDrawdown{0.0};       // on the sampled mark-to-mid PnL path
    double meanQuotedHalfSpreadTicks{0.0}; // (ask - bid) / 2 when both sides quoted
    double meanQuoteDistanceTicks{0.0};    // mean distance of each quote from the external mid
    uint64_t requotes{0};
    uint64_t ordersSent{0};
    uint64_t cancelsSent{0};
    std::vector<MMFill> fills;
};

struct PathResult {
    std::vector<MarketSample> samples; // post burn-in only
    std::vector<TradeRecord> trades;   // post burn-in only
    uint64_t events{0};
    MMPathResult mm;
};

class OrderFlowSimulator {
public:
    explicit OrderFlowSimulator(OrderFlowConfig cfg = OrderFlowConfig{});

    // Runs one path. `mm` may be null (background flow only). The fair-value
    // path and the background order stream depend only on `seed`, so two
    // runs with the same seed and different strategies see the same
    // exogenous randomness (common random numbers). The paths still diverge
    // once the market maker's orders change the book, as they would.
    PathResult runPath(IMarketMaker* mm, uint64_t seed) const;

    const OrderFlowConfig& config() const noexcept { return cfg_; }

private:
    OrderFlowConfig cfg_;
};

// ---------------------------------------------------------------------------
// Analysis helpers
// ---------------------------------------------------------------------------

// Market-quality statistics used to check that the simulated book behaves
// like a plausible market.
struct MarketStats {
    double meanSpreadTicks{0.0};
    double fracSpreadOneTick{0.0};
    double fracOneSided{0.0};
    double fracCrossed{0.0};
    double meanDepth[5]{};            // mean of bid and ask volume k ticks from the best
    double tradesPerMinute{0.0};
    double meanTradeSize{0.0};
    double informedVolumeShare{0.0};  // fraction of traded volume with an informed taker
    double midVolPerSqrtMin{0.0};     // ticks, from 1-minute mid changes
    double fairVolPerSqrtMin{0.0};    // ticks, from 1-minute fair value changes
    double trackingErrorTicks{0.0};   // std of (mid - fair value)
    double tradeReturnAutocorr1{0.0}; // lag-1 autocorrelation of trade-to-trade price changes
    double minutes{0.0};
};

MarketStats computeMarketStats(const std::vector<PathResult>& paths, double sampleInterval);

// Average of `x` per lot over fills: edge, markouts.
struct MarkoutStats {
    double volume{0.0};
    double edgeVsMidTicks{0.0};        // per lot: (mid - price) for buys, (price - mid) for sells, at fill time
    double markout1mTicks{0.0};        // same, with the mid 1 minute later
    double markout5mTicks{0.0};        // same, with the mid 5 minutes later
    double edgeVsFairTicks{0.0};       // same, with the true fair value at fill time
    double informedVolumeShare{0.0};   // share of MM volume traded against informed takers
    double partialFillShare{0.0};      // share of fills that left part of the quote resting
};

MarkoutStats computeMarkouts(const PathResult& path, double sampleInterval);

// Empirical fill intensity of a hypothetical quote delta ticks from mid:
// the rate at which a trade prints at or through mid +/- delta, estimated
// as hits / exposure time over a set of observation start points (a
// censored exponential MLE). This is how AS's lambda(delta) = A exp(-k delta)
// is usually calibrated in practice. It ignores queue position, so it is an
// upper bound on the true fill rate of a resting order.
struct IntensityPoint {
    double deltaTicks;
    double lambda; // per minute, per side
    uint64_t hits;
};

std::vector<IntensityPoint> estimateFillIntensity(
    const std::vector<PathResult>& paths, const std::vector<double>& deltasTicks,
    double horizonMinutes = 5.0, double startEveryMinutes = 0.5);

// Least-squares fit of ln(lambda) = ln(A) - k * delta over points with at
// least `minHits` hits. k is per tick, A per minute.
struct IntensityFit {
    double A{0.0};
    double kPerTick{0.0};
    size_t pointsUsed{0};
};
IntensityFit fitExponentialIntensity(const std::vector<IntensityPoint>& pts, uint64_t minHits = 30);

// Realised volatility of the observed mid in ticks per sqrt(minute), from
// changes over `stepMinutes`.
double estimateMidVolatility(const std::vector<PathResult>& paths, double sampleInterval, double stepMinutes = 1.0);

} // namespace lob
