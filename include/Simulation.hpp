#pragma once

#include "MarketMaker.hpp"
#include "Metrics.hpp"
#include <vector>
#include <random>
#include <fstream>
#include <string>

namespace lob {

struct SimulationConfig {
    double initialPrice{100.0};   // Starting mid-price $100.00
    double sigma{1.5};            // Asset volatility
    double T{1.0};                // Time horizon
    size_t numSteps{20000};       // Number of discrete steps
    double A{140.0};              // Poisson arrival base intensity
    double k{1.5};                // Poisson intensity decay
    double tickSize{0.01};        // $0.01
    uint32_t seed{42};
};

struct StepRecord {
    size_t step;
    double time;
    double midPrice;

    // Avellaneda-Stoikov
    double asBid;
    double asAsk;
    double asReservation;
    int64_t asInventory;
    double asPnL;

    // Naive
    double naiveBid;
    double naiveAsk;
    int64_t naiveInventory;
    double naivePnL;
};

struct SimulationResult {
    SimulationMetrics asMetrics;
    SimulationMetrics naiveMetrics;
    std::vector<StepRecord> trajectory;
};

class MarketSimulator {
public:
    explicit MarketSimulator(SimulationConfig config = SimulationConfig{})
        : config_(config) {}

    SimulationResult runSinglePath(
        AvellanedaStoikovMarketMaker& asMM,
        NaiveFixedSpreadMarketMaker& naiveMM,
        uint32_t pathSeed) const;

    void runMonteCarlo(
        size_t numPaths,
        const std::string& csvOutputPath = "results/monte_carlo_results.csv") const;

    void exportTrajectoryToCsv(
        const std::vector<StepRecord>& trajectory,
        const std::string& csvPath = "results/simulation_trajectory.csv") const;

    const SimulationConfig& config() const noexcept { return config_; }

private:
    SimulationConfig config_;
};

} // namespace lob
