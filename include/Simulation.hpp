#pragma once

#include "MarketMaker.hpp"
#include "Metrics.hpp"
#include <vector>
#include <random>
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

// One step of a path, for plotting. Records strategies 0 ("as_*") and
// 1 ("naive_*") of the list passed to runPath.
struct StepRecord {
    size_t step;
    double time;
    double midPrice;

    double asBid;
    double asAsk;
    double asReservation;
    int64_t asInventory;
    double asPnL;

    double naiveBid;
    double naiveAsk;
    int64_t naiveInventory;
    double naivePnL;
};

class MarketSimulator {
public:
    explicit MarketSimulator(SimulationConfig config = SimulationConfig{})
        : config_(config) {}

    // Runs every strategy on the same simulated path. All strategies see the
    // same price path and the same uniform draws for order arrivals (common
    // random numbers), so differences between them come from their quotes,
    // not from luck. Strategies are reset before the path starts.
    std::vector<PathMetrics> runPath(
        const std::vector<IMarketMaker*>& strategies,
        uint32_t pathSeed,
        std::vector<StepRecord>* trajectory = nullptr) const;

    // Runs numPaths independent paths. Result is indexed [strategy][path].
    std::vector<std::vector<PathMetrics>> runMonteCarlo(
        const std::vector<IMarketMaker*>& strategies,
        size_t numPaths) const;

    [[nodiscard]] uint32_t pathSeed(size_t path) const noexcept {
        return config_.seed + static_cast<uint32_t>(path) * 1013u;
    }

    void exportTrajectoryToCsv(
        const std::vector<StepRecord>& trajectory,
        const std::string& csvPath = "results/simulation_trajectory.csv") const;

    const SimulationConfig& config() const noexcept { return config_; }

private:
    SimulationConfig config_;
};

} // namespace lob
