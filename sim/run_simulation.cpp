#include "Simulation.hpp"
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

using namespace lob;

namespace {

struct Strategy {
    std::string label;
    double halfSpreadParam; // NaN for Avellaneda-Stoikov
    std::unique_ptr<IMarketMaker> mm;
};

std::string fmt(const char* f, double a) {
    char buf[64];
    std::snprintf(buf, sizeof(buf), f, a);
    return buf;
}

std::string pm(double mean, double se, int prec = 2) {
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.*f +/- %.*f", prec, mean, prec, se);
    return buf;
}

void row(const std::string& metric, const std::vector<std::string>& cells) {
    std::printf("  %-34s", metric.c_str());
    for (const auto& c : cells) std::printf("%20s", c.c_str());
    std::printf("\n");
}

void writePathCsv(const std::string& path, const std::vector<Strategy>& strategies,
                  const std::vector<std::vector<PathMetrics>>& results) {
    std::filesystem::create_directories(std::filesystem::path(path).parent_path());
    std::ofstream out(path);
    out << "path_id,strategy,half_spread_param,final_pnl,max_drawdown,inv_std,terminal_inv,min_inv,max_inv,fills,mean_quoted_half_spread\n";
    for (size_t s = 0; s < strategies.size(); ++s) {
        for (size_t p = 0; p < results[s].size(); ++p) {
            const auto& m = results[s][p];
            out << p << "," << strategies[s].label << ",";
            if (std::isnan(strategies[s].halfSpreadParam)) out << ""; else out << strategies[s].halfSpreadParam;
            out << "," << m.finalPnL << "," << m.maxDrawdown << "," << m.inventoryStdDev << ","
                << m.terminalInventory << "," << m.minInventory << "," << m.maxInventory << ","
                << m.fills << "," << m.meanQuotedHalfSpread << "\n";
        }
    }
    std::cout << "Per-path results written to " << path << "\n";
}

void writeSweepCsv(const std::string& path, const std::vector<Strategy>& strategies,
                   const std::vector<EnsembleSummary>& summaries) {
    std::ofstream out(path);
    out << "strategy,half_spread_param,mean_quoted_half_spread,pnl_mean,pnl_se,pnl_std,pnl_to_risk,"
           "inv_std_mean,terminal_inv_std,abs_terminal_inv_mean,max_dd_mean,max_dd_p95,fills_mean\n";
    for (size_t s = 0; s < strategies.size(); ++s) {
        const auto& e = summaries[s];
        out << strategies[s].label << ",";
        if (!std::isnan(strategies[s].halfSpreadParam)) out << strategies[s].halfSpreadParam;
        out << "," << e.meanQuotedHalfSpread << "," << e.pnl.mean << "," << e.pnl.stdError << ","
            << e.pnl.stdDev << "," << e.pnlToRisk() << "," << e.inventoryStdDev.mean << ","
            << e.terminalInventory.stdDev << "," << e.absTerminalInventory.mean << ","
            << e.maxDrawdown.mean << "," << e.maxDrawdown.p95 << "," << e.fills.mean << "\n";
    }
    std::cout << "Ensemble summary written to " << path << "\n";
}

} // namespace

int main(int argc, char* argv[]) {
    size_t numSteps = 20000;
    size_t mcPaths = 500;
    if (argc > 1) numSteps = std::stoull(argv[1]);
    if (argc > 2) mcPaths = std::stoull(argv[2]);

    SimulationConfig cfg;
    cfg.initialPrice = 100.0;
    cfg.sigma = 1.5;
    cfg.T = 1.0;
    cfg.numSteps = numSteps;
    cfg.A = 140.0;
    cfg.k = 1.5;
    cfg.seed = 42;

    AvellanedaStoikovMarketMaker::Params asParams;
    asParams.sigma = cfg.sigma;
    asParams.k = cfg.k;
    asParams.A = cfg.A;
    asParams.T = cfg.T;
    asParams.tickSize = cfg.tickSize;

    // The naive baseline gets the same average half-spread that AS quotes,
    // computed from the AS formula over the simulated time grid.
    AvellanedaStoikovMarketMaker asProbe(asParams);
    const double matchedHalfSpread = asProbe.meanHalfSpread(numSteps);

    std::vector<Strategy> strategies;
    strategies.push_back({"avellaneda_stoikov", std::nan(""),
                          std::make_unique<AvellanedaStoikovMarketMaker>(asParams)});
    auto addNaive = [&](const std::string& label, double h) {
        NaiveFixedSpreadMarketMaker::Params p;
        p.fixedHalfSpread = h;
        p.tickSize = cfg.tickSize;
        strategies.push_back({label, h, std::make_unique<NaiveFixedSpreadMarketMaker>(p)});
    };
    addNaive("naive_matched", matchedHalfSpread);
    const std::vector<double> sweep{0.05, 0.10, 0.20, 0.30, 0.40, 0.50, 0.60, 0.80, 0.90, 1.00, 1.20};
    for (double h : sweep) addNaive("naive_" + fmt("%.2f", h), h);
    const size_t kAS = 0, kMatched = 1, kOldBaseline = 2; // naive_0.05 was the original baseline

    std::vector<IMarketMaker*> mms;
    for (auto& s : strategies) mms.push_back(s.mm.get());

    std::printf("=======================================================================\n");
    std::printf("  MARKET MAKING SIMULATION: Avellaneda-Stoikov vs naive fixed spread\n");
    std::printf("=======================================================================\n");
    std::printf("  Steps per path        : %zu\n", numSteps);
    std::printf("  Monte Carlo paths     : %zu\n", mcPaths);
    std::printf("  sigma / A / k         : %.3f / %.1f / %.3f\n", cfg.sigma, cfg.A, cfg.k);
    std::printf("  AS gamma              : %.3f\n", asParams.gamma);
    std::printf("  Inventory limit       : +/-%lld (both strategies)\n", static_cast<long long>(asParams.maxInventory));
    std::printf("  Matched half-spread   : $%.4f (time-average of the AS half-spread)\n", matchedHalfSpread);
    std::printf("  Note: the strategy is given the true sigma, k and A (no estimation),\n");
    std::printf("        fills carry no adverse selection, and terminal inventory is\n");
    std::printf("        marked to mid with no liquidation cost.\n\n");

    // 1. One path in detail, for the trajectory plots (AS vs matched naive).
    std::vector<StepRecord> trajectory;
    MarketSimulator sim(cfg);
    sim.runPath(mms, cfg.seed, &trajectory);
    sim.exportTrajectoryToCsv(trajectory, "results/simulation_trajectory.csv");

    // 2. Monte Carlo ensemble with common random numbers across strategies.
    std::cout << "Running " << mcPaths << " Monte Carlo paths for " << strategies.size() << " strategies..." << std::endl;
    auto results = sim.runMonteCarlo(mms, mcPaths);

    std::vector<EnsembleSummary> summaries;
    for (size_t s = 0; s < strategies.size(); ++s) {
        summaries.push_back(EnsembleSummary::of(strategies[s].label, results[s]));
    }

    const auto& as = summaries[kAS];
    const auto& nm = summaries[kMatched];
    const auto& n05 = summaries[kOldBaseline];

    std::printf("\n=======================================================================\n");
    std::printf("  HEAD TO HEAD (%zu paths, mean +/- standard error)\n", mcPaths);
    std::printf("=======================================================================\n");
    row("Metric", {"Avellaneda-Stoikov", "Naive (matched)", "Naive ($0.05)"});
    auto three = [&](const std::string& name, auto getter) {
        row(name, {getter(as), getter(nm), getter(n05)});
    };
    three("Mean quoted half-spread ($)", [](const EnsembleSummary& e) { return fmt("%.3f", e.meanQuotedHalfSpread); });
    three("Terminal PnL ($)", [](const EnsembleSummary& e) { return pm(e.pnl.mean, e.pnl.stdError); });
    three("Std of terminal PnL ($)", [](const EnsembleSummary& e) { return fmt("%.2f", e.pnl.stdDev); });
    three("PnL / std(PnL), per horizon", [](const EnsembleSummary& e) { return fmt("%.2f", e.pnlToRisk()); });
    three("Inventory std over time", [](const EnsembleSummary& e) { return pm(e.inventoryStdDev.mean, e.inventoryStdDev.stdError); });
    three("Std of terminal inventory", [](const EnsembleSummary& e) { return fmt("%.2f", e.terminalInventory.stdDev); });
    three("Mean |terminal inventory|", [](const EnsembleSummary& e) { return pm(e.absTerminalInventory.mean, e.absTerminalInventory.stdError); });
    three("Inventory range (all paths)", [](const EnsembleSummary& e) {
        return "[" + std::to_string(e.worstInventoryLow) + ", " + std::to_string(e.worstInventoryHigh) + "]"; });
    three("Max drawdown, mean ($)", [](const EnsembleSummary& e) { return pm(e.maxDrawdown.mean, e.maxDrawdown.stdError); });
    three("Max drawdown, p95 ($)", [](const EnsembleSummary& e) { return fmt("%.2f", e.maxDrawdown.p95); });
    three("Fills per path", [](const EnsembleSummary& e) { return fmt("%.1f", e.fills.mean); });

    // Paired difference (same paths, same random numbers) is the right test.
    std::vector<double> diff;
    for (size_t p = 0; p < mcPaths; ++p) diff.push_back(results[kAS][p].finalPnL - results[kMatched][p].finalPnL);
    const auto d = SampleStats::of(diff);
    std::printf("\n  Paired PnL difference, AS minus matched naive: %s  (t = %.2f)\n",
                pm(d.mean, d.stdError).c_str(), d.stdError > 0 ? d.mean / d.stdError : 0.0);

    std::printf("\n=======================================================================\n");
    std::printf("  NAIVE HALF-SPREAD SWEEP (AS shown for reference)\n");
    std::printf("=======================================================================\n");
    std::printf("  %-20s %8s %18s %10s %10s %10s %10s\n", "Strategy", "Quoted h", "PnL mean+/-SE", "PnL std", "PnL/std", "Inv std", "|q_T|");
    for (size_t s = 0; s < strategies.size(); ++s) {
        const auto& e = summaries[s];
        std::printf("  %-20s %8.3f %18s %10.2f %10.2f %10.2f %10.2f\n", e.label.c_str(), e.meanQuotedHalfSpread,
                    pm(e.pnl.mean, e.pnl.stdError).c_str(), e.pnl.stdDev, e.pnlToRisk(),
                    e.inventoryStdDev.mean, e.absTerminalInventory.mean);
    }
    std::printf("=======================================================================\n\n");

    writePathCsv("results/monte_carlo_results.csv", strategies, results);
    writeSweepCsv("results/spread_sweep.csv", strategies, summaries);
    return 0;
}
