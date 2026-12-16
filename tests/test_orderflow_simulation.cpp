// Tests for the agent-based order-flow simulator and the market maker running
// inside the matching engine.
#include "OrderFlowSimulation.hpp"
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <numeric>
#include <vector>

using namespace lob;

#define ASSERT_TRUE(cond) \
    do { \
        if (!(cond)) { \
            std::cerr << "Assertion FAILED: " #cond << " at " << __FILE__ << ":" << __LINE__ << std::endl; \
            std::exit(1); \
        } \
    } while (0)

#define ASSERT_NEAR(a, b, tol) \
    do { \
        const double a_ = (a), b_ = (b); \
        if (!(std::fabs(a_ - b_) <= (tol))) { \
            std::cerr << "Assertion FAILED: " #a " ~= " #b " (" << a_ << " vs " << b_ << ", tol " << (tol) << ") at " \
                      << __FILE__ << ":" << __LINE__ << std::endl; \
            std::exit(1); \
        } \
    } while (0)

namespace {

OrderFlowConfig shortSession(double minutes = 60.0) {
    OrderFlowConfig c;
    c.sessionLength = minutes;
    c.burnIn = 10.0;
    return c;
}

AvellanedaStoikovMarketMaker makeAS(const OrderFlowConfig& c, double gamma = 0.1) {
    AvellanedaStoikovMarketMaker::Params p;
    p.gamma = gamma;
    p.sigma = 1.3 * c.tickSize;
    p.k = 0.85 / c.tickSize;
    p.T = c.sessionLength;
    p.tickSize = c.tickSize;
    p.maxInventory = 10;
    return AvellanedaStoikovMarketMaker(p);
}

NaiveFixedSpreadMarketMaker makeNaive(const OrderFlowConfig& c, double halfSpreadTicks = 1.25) {
    NaiveFixedSpreadMarketMaker::Params p;
    p.fixedHalfSpread = halfSpreadTicks * c.tickSize;
    p.tickSize = c.tickSize;
    p.maxInventory = 10;
    return NaiveFixedSpreadMarketMaker(p);
}

void testRngMoments() {
    std::cout << "  [Rng] uniform, exponential and normal moments... ";
    SimRng r(123);
    double su = 0, se = 0, sn = 0, sn2 = 0;
    const int n = 200000;
    for (int i = 0; i < n; ++i) {
        const double u = r.uniform();
        ASSERT_TRUE(u >= 0.0 && u < 1.0);
        su += u;
        se += r.exponential(4.0);
        const double z = r.normal();
        sn += z;
        sn2 += z * z;
    }
    ASSERT_NEAR(su / n, 0.5, 0.005);
    ASSERT_NEAR(se / n, 0.25, 0.005);
    ASSERT_NEAR(sn / n, 0.0, 0.01);
    ASSERT_NEAR(sn2 / n, 1.0, 0.02);
    std::cout << "PASSED" << std::endl;
}

void testDeterminism() {
    std::cout << "  [Sim] same seed gives an identical path... ";
    const auto cfg = shortSession();
    OrderFlowSimulator sim(cfg);
    auto a1 = makeAS(cfg), a2 = makeAS(cfg);
    const auto p1 = sim.runPath(&a1, 77);
    const auto p2 = sim.runPath(&a2, 77);
    ASSERT_TRUE(p1.events == p2.events);
    ASSERT_TRUE(p1.trades.size() == p2.trades.size());
    ASSERT_TRUE(p1.mm.fills.size() == p2.mm.fills.size());
    ASSERT_TRUE(p1.mm.pnlLiquidated == p2.mm.pnlLiquidated);
    for (size_t i = 0; i < p1.samples.size(); ++i) {
        ASSERT_TRUE(p1.samples[i].midTicks == p2.samples[i].midTicks);
    }
    const auto p3 = sim.runPath(&a1, 78);
    ASSERT_TRUE(p3.events != p1.events || p3.trades.size() != p1.trades.size());
    std::cout << "PASSED" << std::endl;
}

void testCommonRandomNumbers() {
    std::cout << "  [Sim] fair-value path is shared across strategies (common random numbers)... ";
    const auto cfg = shortSession();
    OrderFlowSimulator sim(cfg);
    auto as = makeAS(cfg);
    auto nv = makeNaive(cfg);
    const auto bg = sim.runPath(nullptr, 5);
    const auto pa = sim.runPath(&as, 5);
    const auto pn = sim.runPath(&nv, 5);
    ASSERT_TRUE(bg.samples.size() == pa.samples.size() && pa.samples.size() == pn.samples.size());
    for (size_t i = 0; i < bg.samples.size(); ++i) {
        ASSERT_TRUE(bg.samples[i].fairTicks == pa.samples[i].fairTicks);
        ASSERT_TRUE(bg.samples[i].fairTicks == pn.samples[i].fairTicks);
    }
    // Before the market maker starts (end of burn-in), the books are identical.
    ASSERT_TRUE(bg.samples.front().midTicks == pa.samples.front().midTicks);
    std::cout << "PASSED" << std::endl;
}

void testBookSanity() {
    std::cout << "  [Sim] book is never crossed and the market maker never crosses itself... ";
    const auto cfg = shortSession(120.0);
    OrderFlowSimulator sim(cfg);
    auto as = makeAS(cfg, 0.05);
    for (uint64_t seed = 1; seed <= 5; ++seed) {
        const auto p = sim.runPath(&as, seed); // throws if a quote ever crossed
        for (const auto& s : p.samples) {
            ASSERT_TRUE(!s.crossed);
            if (s.mmBid && s.mmAsk) ASSERT_TRUE(s.mmBid < s.mmAsk);
        }
        for (size_t i = 1; i < p.trades.size(); ++i) ASSERT_TRUE(p.trades[i].t >= p.trades[i - 1].t);
        for (const auto& tr : p.trades) {
            ASSERT_TRUE(tr.taker != Agent::MarketMaker); // MM only takes at liquidation (after the session)
            ASSERT_TRUE(tr.maker != Agent::Informed);    // informed traders only send IOC orders
        }
    }
    std::cout << "PASSED" << std::endl;
}

// With no market orders and no informed traders nothing ever trades, so the
// mean number of resting orders must equal arrival rate x mean lifetime
// (Little's law): 2 * sum_i lambda(i) / theta(i). This checks the Poisson
// arrival and cancellation machinery end to end.
void testLittlesLaw() {
    std::cout << "  [Sim] resting-order count matches Little's law... ";
    OrderFlowConfig cfg = shortSession(600.0);
    cfg.marketOrderRate = 0.0;
    cfg.informedRate = 0.0;
    OrderFlowSimulator sim(cfg);
    double expected = 0.0;
    for (size_t i = 0; i < cfg.limitRate.size(); ++i) expected += 2.0 * cfg.limitRate[i] / cfg.cancelRate[i];
    double sum = 0.0;
    size_t n = 0;
    for (uint64_t seed = 1; seed <= 10; ++seed) {
        const auto p = sim.runPath(nullptr, seed);
        ASSERT_TRUE(p.trades.empty());
        for (const auto& s : p.samples) { sum += static_cast<double>(s.restingOrders); ++n; }
    }
    ASSERT_NEAR(sum / static_cast<double>(n), expected, 0.03 * expected);
    std::cout << "PASSED (" << sum / static_cast<double>(n) << " vs " << expected << ")" << std::endl;
}

void testMarketMakerAccounting() {
    std::cout << "  [MM] inventory, cash, rebates and liquidation add up... ";
    const auto cfg = shortSession(120.0);
    OrderFlowSimulator sim(cfg);
    for (uint64_t seed = 11; seed <= 15; ++seed) {
        auto nv = makeNaive(cfg, 1.0); // a tight naive quoter builds up inventory
        const auto p = sim.runPath(&nv, seed);
        ASSERT_TRUE(p.mm.active);
        ASSERT_TRUE(!p.mm.fills.empty());
        int64_t inv = 0;
        double cashTicks = 0.0, volume = 0.0;
        for (const auto& f : p.mm.fills) {
            const double sign = f.side == Side::BUY ? 1.0 : -1.0;
            inv += f.side == Side::BUY ? static_cast<int64_t>(f.qty) : -static_cast<int64_t>(f.qty);
            cashTicks -= sign * static_cast<double>(f.price) * f.qty;
            volume += f.qty;
        }
        ASSERT_TRUE(inv == p.mm.terminalInventory);
        cashTicks += cfg.makerRebateTicks * volume;
        const double fairT = p.samples.back().fairTicks;
        const double expectedFair = (cashTicks + static_cast<double>(inv) * fairT) * cfg.tickSize;
        ASSERT_NEAR(p.mm.pnlMarkToFair, expectedFair, 1e-6);
        // Liquidation flattens the position and costs money (spread + taker fee).
        if (p.mm.unliquidated == 0) ASSERT_TRUE(nv.inventory() == 0);
        if (inv != 0) ASSERT_TRUE(p.mm.liquidationCost > 0.0);
        else ASSERT_NEAR(p.mm.liquidationCost, 0.0, 1e-12);
        ASSERT_NEAR(p.mm.pnlMarkToMid - p.mm.liquidationCost, p.mm.pnlLiquidated, 1e-9);
    }
    std::cout << "PASSED" << std::endl;
}

void testPartialFillsAndQueue() {
    std::cout << "  [MM] quotes rest in the queue and get partially filled... ";
    OrderFlowConfig cfg = shortSession(120.0);
    cfg.quoteSize = 3;
    OrderFlowSimulator sim(cfg);
    auto as = makeAS(cfg);
    size_t partial = 0, full = 0;
    for (uint64_t seed = 21; seed <= 25; ++seed) {
        const auto p = sim.runPath(&as, seed);
        for (const auto& f : p.mm.fills) (f.partial ? partial : full) += 1;
        ASSERT_TRUE(p.mm.ordersSent > 0 && p.mm.requotes > 0);
    }
    ASSERT_TRUE(partial > 0);
    ASSERT_TRUE(full > 0);
    std::cout << "PASSED (" << partial << " partial, " << full << " completing fills)" << std::endl;
}

// Informed traders are the source of adverse selection: the same quoter's
// fills are worth less against the true fair value when they are present,
// and a large share of its volume trades against them.
void testAdverseSelection() {
    std::cout << "  [MM] informed flow creates adverse selection... ";
    OrderFlowConfig with = shortSession(240.0);
    OrderFlowConfig without = with;
    without.informedRate = 0.0;
    double edgeWith = 0.0, edgeWithout = 0.0, volWith = 0.0, volWithout = 0.0, informedVol = 0.0;
    for (uint64_t seed = 31; seed <= 50; ++seed) {
        auto a = makeNaive(with);
        auto b = makeNaive(without);
        const auto pw = OrderFlowSimulator(with).runPath(&a, seed);
        const auto po = OrderFlowSimulator(without).runPath(&b, seed);
        const auto mw = computeMarkouts(pw, with.sampleInterval);
        const auto mo = computeMarkouts(po, without.sampleInterval);
        edgeWith += mw.markout5mTicks * mw.volume;
        volWith += mw.volume;
        informedVol += mw.informedVolumeShare * mw.volume;
        edgeWithout += mo.markout5mTicks * mo.volume;
        volWithout += mo.volume;
    }
    edgeWith /= volWith;
    edgeWithout /= volWithout;
    ASSERT_TRUE(edgeWith < edgeWithout - 0.2);
    ASSERT_TRUE(informedVol / volWith > 0.1);
    std::cout << "PASSED (5-min markout " << edgeWith << " vs " << edgeWithout << " ticks/lot)" << std::endl;
}

void testIntensityEstimator() {
    std::cout << "  [Calib] fill-intensity estimator and exponential fit... ";
    // Exact exponential points are recovered.
    std::vector<IntensityPoint> pts;
    for (double d = 0.5; d <= 5.0; d += 0.5) pts.push_back({d, 2.0 * std::exp(-0.7 * d), 1000});
    const auto fit = fitExponentialIntensity(pts);
    ASSERT_NEAR(fit.A, 2.0, 1e-9);
    ASSERT_NEAR(fit.kPerTick, 0.7, 1e-9);
    ASSERT_TRUE(fit.pointsUsed == pts.size());

    // Synthetic path: constant mid at 1000.5, buy prints at 1002 and sell
    // prints at 999 as Poisson streams of rate 1.5 / min each. A quote 1 tick
    // from mid is reached at rate 1.5, one 2 ticks away never.
    PathResult p;
    for (int i = 0; i <= 6000; ++i) {
        MarketSample s;
        s.t = 0.1 * i;
        s.midTicks = 1000.5;
        p.samples.push_back(s);
    }
    SimRng r(9);
    std::vector<TradeRecord> trades;
    for (double t = r.exponential(1.5); t < 600.0; t += r.exponential(1.5)) trades.push_back({t, 1002, 1, Side::BUY, Agent::Noise, Agent::Noise});
    for (double t = r.exponential(1.5); t < 600.0; t += r.exponential(1.5)) trades.push_back({t, 999, 1, Side::SELL, Agent::Noise, Agent::Noise});
    std::sort(trades.begin(), trades.end(), [](const TradeRecord& a, const TradeRecord& b) { return a.t < b.t; });
    p.trades = trades;
    const auto est = estimateFillIntensity({p}, {1.0, 2.0});
    ASSERT_NEAR(est[0].lambda, 1.5, 0.15);
    ASSERT_TRUE(est[1].hits == 0);
    std::cout << "PASSED" << std::endl;
}

void testCalibrationStatsArePlausible() {
    std::cout << "  [Calib] background market has realistic stylised facts... ";
    const auto cfg = shortSession(240.0);
    OrderFlowSimulator sim(cfg);
    std::vector<PathResult> paths;
    for (uint64_t seed = 1; seed <= 10; ++seed) paths.push_back(sim.runPath(nullptr, seed));
    const auto st = computeMarketStats(paths, cfg.sampleInterval);
    ASSERT_TRUE(st.fracCrossed == 0.0);
    ASSERT_TRUE(st.fracOneSided < 0.01);
    ASSERT_TRUE(st.meanSpreadTicks >= 1.0 && st.meanSpreadTicks < 3.0);
    ASSERT_TRUE(st.tradeReturnAutocorr1 < 0.0);     // bid-ask bounce
    ASSERT_TRUE(st.trackingErrorTicks < 4.0);       // informed traders anchor the mid to fair value
    ASSERT_TRUE(st.informedVolumeShare > 0.1 && st.informedVolumeShare < 0.6);
    ASSERT_NEAR(st.fairVolPerSqrtMin, cfg.fairValueVolTicks, 0.05);
    std::cout << "PASSED" << std::endl;
}

} // namespace

int main() {
    std::cout << "========================================" << std::endl;
    std::cout << "Running order-flow simulation tests" << std::endl;
    std::cout << "========================================" << std::endl;
    testRngMoments();
    testDeterminism();
    testCommonRandomNumbers();
    testBookSanity();
    testLittlesLaw();
    testMarketMakerAccounting();
    testPartialFillsAndQueue();
    testAdverseSelection();
    testIntensityEstimator();
    testCalibrationStatsArePlausible();
    std::cout << "All order-flow simulation tests passed." << std::endl;
    return 0;
}
