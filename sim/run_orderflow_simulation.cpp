// Market making inside the real matching engine, driven by simulated order flow.
//
// Protocol (no parameter is ever chosen on the paths it is evaluated on):
//   1. Calibration set (seeds disjoint from the test set), background flow only:
//      check market quality, estimate sigma from the observed mid and fit the
//      AS fill-intensity curve lambda(delta) = A exp(-k delta) from trade prints.
//   2. Still on the calibration set: pick AS's risk aversion gamma from a grid
//      (highest mean liquidated PnL), then pick the naive quoter's
//      half-spread so its *realised* quoted spread matches AS's.
//   3. Test set: run AS and the matched naive quoter on the same seeds
//      (common random numbers) and report ensemble statistics.
//   4. Sensitivity: change one market assumption or one strategy parameter at
//      a time, keeping everything calibrated in step 1-2 frozen.

#include "OrderFlowSimulation.hpp"
#include "Metrics.hpp"
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

using namespace lob;

namespace {

constexpr uint64_t kCalibrationSeedBase = 1'000'000;
constexpr uint64_t kTestSeedBase = 2'000'000;
const std::string kOutDir = "results/orderflow";

struct Calibrated {
    double sigmaTicks{0.0};   // ticks per sqrt(minute)
    IntensityFit intensity;   // k per tick, A per minute
    double gamma{0.0};
    double asHalfSpreadTicks{0.0};
    double naiveHalfSpreadTicks{0.0};
};

using Factory = std::function<std::unique_ptr<IMarketMaker>()>;

// Per-path numbers we aggregate.
struct Row {
    double pnlLiq, pnlMid, pnlFair, liqCost, invStd, absQT, maxDD, fills, volume;
    double halfSpread, quoteDist, edgeMid, mk1, mk5, edgeFair, informedShare, partialShare;
    double unliquidated;
};

Row toRow(const PathResult& p, double sampleInterval, double tickSize) {
    // Money is reported in ticks x lots (one lot moving one tick), which is
    // independent of the lot size the CST units stand for.
    const auto& m = p.mm;
    const auto mk = computeMarkouts(p, sampleInterval);
    const double perTick = 1.0 / tickSize;
    double fills = static_cast<double>(m.fills.size());
    return {m.pnlLiquidated * perTick, m.pnlMarkToMid * perTick, m.pnlMarkToFair * perTick, m.liquidationCost * perTick,
            m.inventoryStdDev, std::fabs(static_cast<double>(m.terminalInventory)), m.maxDrawdown * perTick, fills, mk.volume,
            m.meanQuotedHalfSpreadTicks, m.meanQuoteDistanceTicks, mk.edgeVsMidTicks, mk.markout1mTicks,
            mk.markout5mTicks, mk.edgeVsFairTicks, mk.informedVolumeShare, mk.partialFillShare,
            std::fabs(static_cast<double>(m.unliquidated))};
}

std::vector<Row> runMany(const OrderFlowSimulator& sim, const Factory& make, uint64_t seedBase, size_t n,
                         std::vector<PathResult>* keep = nullptr) {
    std::vector<Row> rows;
    rows.reserve(n);
    auto mm = make();
    for (size_t i = 0; i < n; ++i) {
        PathResult p = sim.runPath(mm.get(), seedBase + i);
        rows.push_back(toRow(p, sim.config().sampleInterval, sim.config().tickSize));
        if (keep) keep->push_back(std::move(p));
    }
    return rows;
}

SampleStats col(const std::vector<Row>& rows, double Row::*f) {
    std::vector<double> xs;
    xs.reserve(rows.size());
    for (const auto& r : rows) xs.push_back(r.*f);
    return SampleStats::of(xs);
}

SampleStats pairedDiff(const std::vector<Row>& a, const std::vector<Row>& b, double Row::*f) {
    std::vector<double> xs;
    for (size_t i = 0; i < a.size() && i < b.size(); ++i) xs.push_back(a[i].*f - b[i].*f);
    return SampleStats::of(xs);
}

double ratio(const SampleStats& s) { return s.stdDev > 0 ? s.mean / s.stdDev : 0.0; }

std::string pm(const SampleStats& s, int prec = 2) {
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.*f +/- %.*f", prec, s.mean, prec, s.stdError);
    return buf;
}

std::string f2(double x, int prec = 2) {
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.*f", prec, x);
    return buf;
}

Factory asFactory(const OrderFlowConfig& cfg, double sigmaTicks, double kPerTick, double gamma, int64_t maxInv) {
    return [=]() {
        AvellanedaStoikovMarketMaker::Params p;
        p.gamma = gamma;
        p.sigma = sigmaTicks * cfg.tickSize; // dollars per sqrt(minute)
        p.k = kPerTick / cfg.tickSize;       // per dollar
        p.T = cfg.sessionLength;             // minutes
        p.tickSize = cfg.tickSize;
        p.maxInventory = maxInv;
        return std::make_unique<AvellanedaStoikovMarketMaker>(p);
    };
}

Factory naiveFactory(const OrderFlowConfig& cfg, double halfSpreadTicks, int64_t maxInv) {
    return [=]() {
        NaiveFixedSpreadMarketMaker::Params p;
        p.fixedHalfSpread = halfSpreadTicks * cfg.tickSize;
        p.tickSize = cfg.tickSize;
        p.maxInventory = maxInv;
        return std::make_unique<NaiveFixedSpreadMarketMaker>(p);
    };
}

void printMarketStats(const char* title, const MarketStats& s) {
    std::printf("  %s\n", title);
    std::printf("    mean spread %.2f ticks, one tick %.0f%% of the time, one-sided %.2f%%, crossed %.2f%%\n",
                s.meanSpreadTicks, 100 * s.fracSpreadOneTick, 100 * s.fracOneSided, 100 * s.fracCrossed);
    std::printf("    mean depth at best .. best+4 (lots): %.2f %.2f %.2f %.2f %.2f\n",
                s.meanDepth[0], s.meanDepth[1], s.meanDepth[2], s.meanDepth[3], s.meanDepth[4]);
    std::printf("    %.2f prints/min, informed share of volume %.0f%%\n", s.tradesPerMinute, 100 * s.informedVolumeShare);
    std::printf("    mid vol %.2f ticks/sqrt(min) (fair value %.2f), std(mid - fair) %.2f ticks\n",
                s.midVolPerSqrtMin, s.fairVolPerSqrtMin, s.trackingErrorTicks);
    std::printf("    lag-1 autocorrelation of trade-price changes %.3f\n", s.tradeReturnAutocorr1);
}

void writeMarketStatsCsv(std::ofstream& out, const std::string& label, const MarketStats& s) {
    out << label << "," << s.meanSpreadTicks << "," << s.fracSpreadOneTick << "," << s.fracOneSided << ","
        << s.fracCrossed << "," << s.meanDepth[0] << "," << s.meanDepth[1] << "," << s.meanDepth[2] << ","
        << s.meanDepth[3] << "," << s.meanDepth[4] << "," << s.tradesPerMinute << "," << s.informedVolumeShare << ","
        << s.midVolPerSqrtMin << "," << s.fairVolPerSqrtMin << "," << s.trackingErrorTicks << ","
        << s.tradeReturnAutocorr1 << "\n";
}

struct Check {
    std::string what;
    bool ok;
    std::string detail;
};

} // namespace

int main(int argc, char* argv[]) {
    size_t testPaths = 500;
    size_t calibPaths = 100;
    size_t sensPaths = 200;
    if (argc > 1) testPaths = std::stoull(argv[1]);
    if (argc > 2) calibPaths = std::stoull(argv[2]);
    if (argc > 3) sensPaths = std::stoull(argv[3]);
    std::filesystem::create_directories(kOutDir);

    const OrderFlowConfig base;
    const int64_t maxInv = 10;
    const OrderFlowSimulator baseSim(base);

    std::printf("=====================================================================\n");
    std::printf("  MARKET MAKING IN THE MATCHING ENGINE WITH SIMULATED ORDER FLOW\n");
    std::printf("=====================================================================\n");
    std::printf("  Session %.0f min after %.0f min burn-in, tick $%.2f, quote size %u lots, inventory limit +/-%lld\n",
                base.sessionLength, base.burnIn, base.tickSize, base.quoteSize, static_cast<long long>(maxInv));
    std::printf("  Noise flow: Cont-Stoikov-Talreja (2010) estimates; fair value vol %.2f ticks/sqrt(min);\n",
                base.fairValueVolTicks);
    std::printf("  informed arrivals %.1f/min, size %u, edge %.1f tick; requote every %.2f min\n",
                base.informedRate, base.informedSize, base.informedEdgeTicks, base.requoteInterval);
    std::printf("  Fees: maker rebate %.2f tick/lot, taker fee %.2f tick/lot\n", base.makerRebateTicks, base.takerFeeTicks);
    std::printf("  Paths: %zu calibration, %zu test (disjoint seeds), %zu per sensitivity scenario\n\n",
                calibPaths, testPaths, sensPaths);

    // ------------------------------------------------------------------
    // 1. Calibration set, background flow only.
    // ------------------------------------------------------------------
    std::vector<PathResult> background;
    for (size_t i = 0; i < calibPaths; ++i) background.push_back(baseSim.runPath(nullptr, kCalibrationSeedBase + i));
    const MarketStats bgStats = computeMarketStats(background, base.sampleInterval);

    OrderFlowConfig cstOnly = base;
    cstOnly.informedRate = 0.0;
    cstOnly.fairValueVolTicks = 0.0;
    std::vector<PathResult> cstPaths;
    for (size_t i = 0; i < calibPaths; ++i) {
        cstPaths.push_back(OrderFlowSimulator(cstOnly).runPath(nullptr, kCalibrationSeedBase + i));
    }
    const MarketStats cstStats = computeMarketStats(cstPaths, base.sampleInterval);

    std::printf("1. CALIBRATION CHECKS (background flow only, calibration seeds)\n");
    printMarketStats("Pure CST noise flow (no fair value, no informed traders):", cstStats);
    printMarketStats("Base market (CST noise + fair value + informed traders):", bgStats);

    std::vector<Check> checks;
    checks.push_back({"Book never crossed", bgStats.fracCrossed == 0.0, f2(100 * bgStats.fracCrossed) + "%"});
    checks.push_back({"Book almost never one-sided (< 1%)", bgStats.fracOneSided < 0.01, f2(100 * bgStats.fracOneSided) + "%"});
    checks.push_back({"Large-tick regime: spread is 1 tick most of the time (> 50%)", bgStats.fracSpreadOneTick > 0.5,
                      f2(100 * bgStats.fracSpreadOneTick, 0) + "%"});
    checks.push_back({"Mean spread between 1 and 3 ticks", bgStats.meanSpreadTicks >= 1.0 && bgStats.meanSpreadTicks <= 3.0,
                      f2(bgStats.meanSpreadTicks)});
    checks.push_back({"Bid-ask bounce: lag-1 trade-price autocorrelation < 0", bgStats.tradeReturnAutocorr1 < 0.0,
                      f2(bgStats.tradeReturnAutocorr1, 3)});
    checks.push_back({"Price discovery: mid tracks fair value (std(mid - V) < 3 ticks)", bgStats.trackingErrorTicks < 3.0,
                      f2(bgStats.trackingErrorTicks)});
    checks.push_back({"Informed share of volume between 10% and 50%",
                      bgStats.informedVolumeShare > 0.1 && bgStats.informedVolumeShare < 0.5,
                      f2(100 * bgStats.informedVolumeShare, 0) + "%"});
    std::printf("\n  Stylised-fact checks:\n");
    for (const auto& c : checks) std::printf("    [%s] %-66s %s\n", c.ok ? " ok " : "FAIL", c.what.c_str(), c.detail.c_str());

    {
        std::ofstream out(kOutDir + "/calibration_market_stats.csv");
        out << "market,mean_spread_ticks,frac_spread_one_tick,frac_one_sided,frac_crossed,depth0,depth1,depth2,depth3,depth4,"
               "prints_per_min,informed_volume_share,mid_vol,fair_vol,tracking_error,trade_autocorr1\n";
        writeMarketStatsCsv(out, "cst_only", cstStats);
        writeMarketStatsCsv(out, "base", bgStats);
    }

    Calibrated cal;
    cal.sigmaTicks = estimateMidVolatility(background, base.sampleInterval, 1.0);
    std::vector<double> deltas;
    for (double d = 0.5; d <= 6.01; d += 0.5) deltas.push_back(d);
    const auto intensity = estimateFillIntensity(background, deltas);
    cal.intensity = fitExponentialIntensity(intensity);
    {
        std::ofstream out(kOutDir + "/fill_intensity.csv");
        out << "delta_ticks,lambda_per_min,hits,fit_lambda\n";
        for (const auto& p : intensity) {
            out << p.deltaTicks << "," << p.lambda << "," << p.hits << ","
                << cal.intensity.A * std::exp(-cal.intensity.kPerTick * p.deltaTicks) << "\n";
        }
    }
    std::printf("\n  Estimated from the calibration set (what the strategy is given):\n");
    std::printf("    sigma of observed mid      : %.3f ticks/sqrt(min)  (fair value's true vol is %.2f)\n",
                cal.sigmaTicks, base.fairValueVolTicks);
    std::printf("    fill intensity A exp(-k d) : A = %.3f /min, k = %.3f /tick (%zu points)\n",
                cal.intensity.A, cal.intensity.kPerTick, cal.intensity.pointsUsed);

    // ------------------------------------------------------------------
    // 2. Choose gamma and the matched naive spread on the calibration set.
    // ------------------------------------------------------------------
    const std::vector<double> gammas{0.02, 0.05, 0.1, 0.2, 0.5, 1.0, 2.0};
    std::printf("\n2. STRATEGY SET-UP ON THE CALIBRATION SET\n");
    std::printf("  %-8s %18s %10s %10s %12s\n", "gamma", "liq. PnL (ticks)", "PnL/std", "inv std", "half-spread");
    double bestScore = -1e300;
    {
        std::ofstream out(kOutDir + "/gamma_selection.csv");
        out << "gamma,pnl_liq_mean,pnl_liq_se,pnl_liq_std,inv_std,half_spread_ticks\n";
        for (double g : gammas) {
            auto rows = runMany(baseSim, asFactory(base, cal.sigmaTicks, cal.intensity.kPerTick, g, maxInv),
                                kCalibrationSeedBase, calibPaths);
            const auto pnl = col(rows, &Row::pnlLiq);
            const auto hs = col(rows, &Row::halfSpread);
            std::printf("  %-8.2f %18s %10.2f %10.2f %12.2f\n", g, pm(pnl).c_str(), ratio(pnl),
                        col(rows, &Row::invStd).mean, hs.mean);
            out << g << "," << pnl.mean << "," << pnl.stdError << "," << pnl.stdDev << ","
                << col(rows, &Row::invStd).mean << "," << hs.mean << "\n";
            if (pnl.mean > bestScore) {
                bestScore = pnl.mean;
                cal.gamma = g;
                cal.asHalfSpreadTicks = hs.mean;
            }
        }
    }
    std::printf("  -> gamma = %.2f (highest mean liquidated PnL); AS quotes a mean half-spread of %.3f ticks\n",
                cal.gamma, cal.asHalfSpreadTicks);

    double bestGap = 1e300;
    for (double h = 0.25; h <= 4.01; h += 0.125) {
        auto rows = runMany(baseSim, naiveFactory(base, h, maxInv), kCalibrationSeedBase, calibPaths);
        const double realised = col(rows, &Row::halfSpread).mean;
        if (std::fabs(realised - cal.asHalfSpreadTicks) < bestGap) {
            bestGap = std::fabs(realised - cal.asHalfSpreadTicks);
            cal.naiveHalfSpreadTicks = h;
        }
    }
    std::printf("  -> naive half-spread parameter %.2f ticks gives the closest realised spread\n\n",
                cal.naiveHalfSpreadTicks);

    // ------------------------------------------------------------------
    // 3. Test set.
    // ------------------------------------------------------------------
    const Factory makeAS = asFactory(base, cal.sigmaTicks, cal.intensity.kPerTick, cal.gamma, maxInv);
    const Factory makeNaive = naiveFactory(base, cal.naiveHalfSpreadTicks, maxInv);
    std::vector<PathResult> asPaths;
    const auto asRows = runMany(baseSim, makeAS, kTestSeedBase, testPaths, &asPaths);
    const auto nvRows = runMany(baseSim, makeNaive, kTestSeedBase, testPaths);

    std::printf("3. TEST SET: %zu paths, mean +/- standard error. Money in ticks x lots (1 lot moving 1 tick)\n", testPaths);
    std::printf("  %-44s %22s %22s\n", "Metric", "Avellaneda-Stoikov", "Naive (same spread)");
    auto line = [&](const char* name, double Row::*f, int prec = 2) {
        std::printf("  %-44s %22s %22s\n", name, pm(col(asRows, f), prec).c_str(), pm(col(nvRows, f), prec).c_str());
    };
    auto lineV = [&](const char* name, const std::string& a, const std::string& b) {
        std::printf("  %-44s %22s %22s\n", name, a.c_str(), b.c_str());
    };
    line("Quoted half-spread (ticks)", &Row::halfSpread, 3);
    line("PnL after liquidation", &Row::pnlLiq);
    lineV("Std of PnL after liquidation", f2(col(asRows, &Row::pnlLiq).stdDev), f2(col(nvRows, &Row::pnlLiq).stdDev));
    lineV("Mean / std of PnL (per session)", f2(ratio(col(asRows, &Row::pnlLiq))), f2(ratio(col(nvRows, &Row::pnlLiq))));
    line("PnL marked to mid, no liquidation", &Row::pnlMid);
    line("Liquidation cost (incl. taker fee)", &Row::liqCost);
    line("Fills per session", &Row::fills, 1);
    line("Volume per session (lots)", &Row::volume, 1);
    line("Inventory std over time (lots)", &Row::invStd);
    line("|Terminal inventory| (lots)", &Row::absQT);
    line("Max drawdown", &Row::maxDD);
    line("Edge at fill vs mid (ticks/lot)", &Row::edgeMid, 3);
    line("Markout vs mid after 1 min (ticks/lot)", &Row::mk1, 3);
    line("Markout vs mid after 5 min (ticks/lot)", &Row::mk5, 3);
    line("Edge vs true fair value (ticks/lot)", &Row::edgeFair, 3);
    line("Share of volume vs informed takers", &Row::informedShare, 3);
    line("Share of fills that were partial", &Row::partialShare, 3);
    const auto diff = pairedDiff(asRows, nvRows, &Row::pnlLiq);
    std::printf("\n  Paired difference in liquidated PnL, AS minus naive: %s  (t = %.2f)\n",
                pm(diff).c_str(), diff.stdError > 0 ? diff.mean / diff.stdError : 0.0);
    double unliq = 0.0;
    for (const auto& r : asRows) unliq += r.unliquidated;
    for (const auto& r : nvRows) unliq += r.unliquidated;
    std::printf("  Lots the book could not absorb at liquidation (all paths, both strategies): %.0f\n\n", unliq);

    {
        std::ofstream out(kOutDir + "/test_paths.csv");
        out << "path,strategy,pnl_liquidated,pnl_mark_to_mid,pnl_mark_to_fair,liquidation_cost,inv_std,abs_terminal_inv,"
               "max_drawdown,fills,volume,half_spread_ticks,edge_mid,markout_1m,markout_5m,edge_fair,informed_share,partial_share\n";
        auto dump = [&](const std::vector<Row>& rows, const char* name) {
            for (size_t i = 0; i < rows.size(); ++i) {
                const auto& r = rows[i];
                out << i << "," << name << "," << r.pnlLiq << "," << r.pnlMid << "," << r.pnlFair << "," << r.liqCost << ","
                    << r.invStd << "," << r.absQT << "," << r.maxDD << "," << r.fills << "," << r.volume << ","
                    << r.halfSpread << "," << r.edgeMid << "," << r.mk1 << "," << r.mk5 << "," << r.edgeFair << ","
                    << r.informedShare << "," << r.partialShare << "\n";
            }
        };
        dump(asRows, "avellaneda_stoikov");
        dump(nvRows, "naive_matched");
    }
    {
        // One test path in detail, for the plots.
        std::ofstream out(kOutDir + "/as_trajectory.csv");
        out << "t,fair,mid,spread,mm_bid,mm_ask,inventory,pnl_mid\n";
        for (const auto& s : asPaths.front().samples) {
            out << s.t << "," << s.fairTicks << "," << s.midTicks << "," << s.spreadTicks << "," << s.mmBid << ","
                << s.mmAsk << "," << s.mmInventory << "," << s.mmPnLMid << "\n";
        }
    }

    // ------------------------------------------------------------------
    // 4. Sensitivity: one change at a time, calibration frozen.
    // ------------------------------------------------------------------
    struct Scenario {
        std::string name;
        std::function<void(OrderFlowConfig&)> market;
        double sigmaMul{1.0}, kMul{1.0}, gamma{-1.0};
    };
    std::vector<Scenario> scenarios{
        {"base", [](OrderFlowConfig&) {}},
        {"no informed traders", [](OrderFlowConfig& c) { c.informedRate = 0.0; }},
        {"informed arrivals x2", [](OrderFlowConfig& c) { c.informedRate *= 2.0; }},
        {"informed order size 2", [](OrderFlowConfig& c) { c.informedSize = 2; }},
        {"fair-value vol x2", [](OrderFlowConfig& c) { c.fairValueVolTicks *= 2.0; }},
        {"noise limit-order rate x0.5", [](OrderFlowConfig& c) { for (auto& r : c.limitRate) r *= 0.5; }},
        {"noise market-order rate x2", [](OrderFlowConfig& c) { c.marketOrderRate *= 2.0; }},
        {"requote every 0.02 min (faster)", [](OrderFlowConfig& c) { c.requoteInterval = 0.02; }},
        {"requote every 0.5 min (slower)", [](OrderFlowConfig& c) { c.requoteInterval = 0.5; }},
        {"no maker rebate, no taker fee", [](OrderFlowConfig& c) { c.makerRebateTicks = 0.0; c.takerFeeTicks = 0.0; }},
        {"quote size 1 lot", [](OrderFlowConfig& c) { c.quoteSize = 1; }},
        {"quote size 5 lots", [](OrderFlowConfig& c) { c.quoteSize = 5; }},
        {"AS sigma misestimated x0.5", [](OrderFlowConfig&) {}, 0.5},
        {"AS sigma misestimated x2", [](OrderFlowConfig&) {}, 2.0},
        {"AS k misestimated x0.5", [](OrderFlowConfig&) {}, 1.0, 0.5},
        {"AS k misestimated x2", [](OrderFlowConfig&) {}, 1.0, 2.0},
    };
    for (double g : gammas) {
        if (g != cal.gamma) scenarios.push_back({"AS gamma = " + f2(g), [](OrderFlowConfig&) {}, 1.0, 1.0, g});
    }

    std::printf("4. SENSITIVITY (%zu test paths each; strategy calibration frozen)\n", sensPaths);
    std::printf("  %-32s %17s %8s %17s %8s %17s %7s %7s %7s %7s\n", "Scenario", "AS liq. PnL", "AS std", "Naive liq. PnL",
                "Nv std", "AS - naive", "AS inv", "Nv inv", "AS mk5", "Nv mk5");
    std::ofstream sens(kOutDir + "/sensitivity.csv");
    sens << "scenario,as_pnl_mean,as_pnl_se,as_pnl_std,naive_pnl_mean,naive_pnl_se,naive_pnl_std,diff_mean,diff_se,"
            "as_inv_std,naive_inv_std,as_markout5,naive_markout5,as_edge_fair,naive_edge_fair,as_liq_cost,naive_liq_cost\n";
    for (const auto& sc : scenarios) {
        OrderFlowConfig c = base;
        sc.market(c);
        const OrderFlowSimulator sim(c);
        const double g = sc.gamma > 0 ? sc.gamma : cal.gamma;
        const auto a = runMany(sim, asFactory(c, cal.sigmaTicks * sc.sigmaMul, cal.intensity.kPerTick * sc.kMul, g, maxInv),
                               kTestSeedBase, sensPaths);
        const auto n = runMany(sim, makeNaive, kTestSeedBase, sensPaths);
        const auto ap = col(a, &Row::pnlLiq), np = col(n, &Row::pnlLiq), d = pairedDiff(a, n, &Row::pnlLiq);
        std::printf("  %-32s %17s %8.2f %17s %8.2f %17s %7.2f %7.2f %7.2f %7.2f\n", sc.name.c_str(), pm(ap).c_str(),
                    ap.stdDev, pm(np).c_str(), np.stdDev, pm(d).c_str(), col(a, &Row::invStd).mean,
                    col(n, &Row::invStd).mean, col(a, &Row::mk5).mean, col(n, &Row::mk5).mean);
        sens << '"' << sc.name << '"' << "," << ap.mean << "," << ap.stdError << "," << ap.stdDev << "," << np.mean << ","
             << np.stdError << "," << np.stdDev << "," << d.mean << "," << d.stdError << "," << col(a, &Row::invStd).mean
             << "," << col(n, &Row::invStd).mean << "," << col(a, &Row::mk5).mean << "," << col(n, &Row::mk5).mean << ","
             << col(a, &Row::edgeFair).mean << "," << col(n, &Row::edgeFair).mean << "," << col(a, &Row::liqCost).mean
             << "," << col(n, &Row::liqCost).mean << "\n";
    }

    // ------------------------------------------------------------------
    // 5. Is any naive spread as good as AS? Sweep on the test set.
    // ------------------------------------------------------------------
    std::printf("\n5. NAIVE HALF-SPREAD SWEEP (%zu test paths; base market)\n", sensPaths);
    std::printf("  %-22s %12s %17s %8s %8s %8s\n", "Strategy", "Quoted h", "Liq. PnL", "Std", "PnL/std", "Inv std");
    std::ofstream sweep(kOutDir + "/naive_sweep.csv");
    sweep << "strategy,half_spread_param,quoted_half_spread,pnl_mean,pnl_se,pnl_std,inv_std\n";
    auto sweepRow = [&](const std::string& name, double param, const std::vector<Row>& rows) {
        const auto p = col(rows, &Row::pnlLiq);
        const double h = col(rows, &Row::halfSpread).mean;
        const double inv = col(rows, &Row::invStd).mean;
        std::printf("  %-22s %12.2f %17s %8.2f %8.2f %8.2f\n", name.c_str(), h, pm(p).c_str(), p.stdDev, ratio(p), inv);
        sweep << name << "," << param << "," << h << "," << p.mean << "," << p.stdError << "," << p.stdDev << "," << inv << "\n";
    };
    sweepRow("avellaneda_stoikov", std::nan(""), runMany(baseSim, makeAS, kTestSeedBase, sensPaths));
    for (double h : {0.5, 0.75, 1.0, 1.5, 2.0, 2.5, 3.0, 4.0}) {
        sweepRow("naive_" + f2(h), h, runMany(baseSim, naiveFactory(base, h, maxInv), kTestSeedBase, sensPaths));
    }

    std::printf("\n  Results written to %s/\n", kOutDir.c_str());
    return 0;
}
