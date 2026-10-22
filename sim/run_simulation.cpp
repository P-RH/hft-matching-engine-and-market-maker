#include "Simulation.hpp"
#include <iostream>

using namespace lob;

int main(int argc, char* argv[]) {
    size_t numSteps = 20000;
    size_t mcPaths = 200;

    if (argc > 1) {
        numSteps = std::stoull(argv[1]);
    }
    if (argc > 2) {
        mcPaths = std::stoull(argv[2]);
    }

    std::cout << "=======================================================\n";
    std::cout << "       MARKET MAKING SIMULATION & STRATEGY BENCHMARK    \n";
    std::cout << "       Avellaneda-Stoikov vs. Naive Fixed-Spread Quoter \n";
    std::cout << "=======================================================\n";
    std::cout << "  Steps per Path       : " << numSteps << "\n";
    std::cout << "  Monte Carlo Paths    : " << mcPaths << "\n";
    std::cout << "  Price Volatility (s) : $1.50\n";
    std::cout << "  Arrival Intensity (A): 140.0\n";
    std::cout << "  Decay Parameter (k)  : 1.5\n";
    std::cout << "  AS Risk Aversion (g) : 0.1\n";
    std::cout << "=======================================================\n\n";

    SimulationConfig cfg;
    cfg.initialPrice = 100.0;
    cfg.sigma = 1.5;
    cfg.T = 1.0;
    cfg.numSteps = numSteps;
    cfg.A = 140.0;
    cfg.k = 1.5;
    cfg.seed = 42;

    MarketSimulator sim(cfg);

    AvellanedaStoikovMarketMaker asMM;
    NaiveFixedSpreadMarketMaker naiveMM;

    // 1. Detailed Single Path Run
    std::cout << ">>> Running high-resolution single-path simulation..." << std::endl;
    SimulationResult singlePathRes = sim.runSinglePath(asMM, naiveMM, 42);

    singlePathRes.asMetrics.print();
    singlePathRes.naiveMetrics.print();

    sim.exportTrajectoryToCsv(singlePathRes.trajectory, "results/simulation_trajectory.csv");

    // 2. Monte Carlo Ensemble Run
    std::cout << "\n>>> Running Monte Carlo ensemble (" << mcPaths << " paths)..." << std::endl;
    sim.runMonteCarlo(mcPaths, "results/monte_carlo_results.csv");

    return 0;
}
