#include "Simulation.hpp"
#include <cmath>
#include <iostream>
#include <fstream>
#include <filesystem>

namespace lob {

std::vector<PathMetrics> MarketSimulator::runPath(
    const std::vector<IMarketMaker*>& strategies,
    uint32_t pathSeed,
    std::vector<StepRecord>* trajectory) const {

    const size_t n = strategies.size();
    for (auto* mm : strategies) mm->reset();

    std::mt19937_64 rng(pathSeed);
    std::normal_distribution<double> normDist(0.0, 1.0);
    std::uniform_real_distribution<double> unifDist(0.0, 1.0);

    const double dt = config_.T / static_cast<double>(config_.numSteps);
    const double sqrtDt = std::sqrt(dt);
    double currentPrice = config_.initialPrice;

    std::vector<std::vector<double>> pnl(n);
    std::vector<std::vector<int64_t>> inv(n);
    std::vector<double> sumHalfSpread(n, 0.0);
    for (size_t s = 0; s < n; ++s) {
        pnl[s].reserve(config_.numSteps);
        inv[s].reserve(config_.numSteps);
    }
    if (trajectory) {
        trajectory->clear();
        trajectory->reserve(config_.numSteps);
    }

    std::vector<MMQuote> quotes(n);

    for (size_t step = 0; step < config_.numSteps; ++step) {
        const double t = static_cast<double>(step) * dt;
        const double tau = (config_.T - t) / config_.T;

        // 1. Every strategy quotes and we record its state before fills.
        for (size_t s = 0; s < n; ++s) {
            quotes[s] = strategies[s]->computeQuotes(currentPrice, tau);
            pnl[s].push_back(strategies[s]->pnl(currentPrice));
            inv[s].push_back(strategies[s]->inventory());
            sumHalfSpread[s] += 0.5 * static_cast<double>(quotes[s].askPrice - quotes[s].bidPrice) * config_.tickSize;
        }

        if (trajectory && n >= 2) {
            StepRecord rec{};
            rec.step = step;
            rec.time = t;
            rec.midPrice = currentPrice;
            rec.asBid = static_cast<double>(quotes[0].bidPrice) * config_.tickSize;
            rec.asAsk = static_cast<double>(quotes[0].askPrice) * config_.tickSize;
            rec.asReservation = quotes[0].reservationPrice;
            rec.asInventory = inv[0].back();
            rec.asPnL = pnl[0].back();
            rec.naiveBid = static_cast<double>(quotes[1].bidPrice) * config_.tickSize;
            rec.naiveAsk = static_cast<double>(quotes[1].askPrice) * config_.tickSize;
            rec.naiveInventory = inv[1].back();
            rec.naivePnL = pnl[1].back();
            trajectory->push_back(rec);
        }

        // 2. Poisson order arrivals. One pair of uniforms per step is shared by
        //    all strategies, so a strategy quoting closer to mid is filled on a
        //    superset of the events that fill a wider one.
        const double uAsk = unifDist(rng);
        const double uBid = unifDist(rng);

        for (size_t s = 0; s < n; ++s) {
            const double ask = static_cast<double>(quotes[s].askPrice) * config_.tickSize;
            const double bid = static_cast<double>(quotes[s].bidPrice) * config_.tickSize;
            const double lambdaAsk = config_.A * std::exp(-config_.k * std::max(ask - currentPrice, 0.0));
            const double lambdaBid = config_.A * std::exp(-config_.k * std::max(currentPrice - bid, 0.0));
            const double pAsk = 1.0 - std::exp(-lambdaAsk * dt);
            const double pBid = 1.0 - std::exp(-lambdaBid * dt);

            if (quotes[s].askQty > 0 && uAsk < pAsk) {
                strategies[s]->onFill(Side::SELL, quotes[s].askPrice, 1);
            }
            if (quotes[s].bidQty > 0 && uBid < pBid) {
                strategies[s]->onFill(Side::BUY, quotes[s].bidPrice, 1);
            }
        }

        // 3. Mid-price moves by arithmetic Brownian motion: dS = sigma * dW.
        //    Note: independent of the fills above (no adverse selection).
        const double dW = sqrtDt * normDist(rng);
        currentPrice += config_.sigma * dW;
        if (currentPrice < 1.0) currentPrice = 1.0;
    }

    std::vector<PathMetrics> out;
    out.reserve(n);
    for (size_t s = 0; s < n; ++s) {
        out.push_back(PathMetrics::compute(pnl[s], inv[s], sumHalfSpread[s], strategies[s]->fillCount()));
    }
    return out;
}

std::vector<std::vector<PathMetrics>> MarketSimulator::runMonteCarlo(
    const std::vector<IMarketMaker*>& strategies,
    size_t numPaths) const {

    std::vector<std::vector<PathMetrics>> results(strategies.size());
    for (auto& r : results) r.reserve(numPaths);
    for (size_t path = 0; path < numPaths; ++path) {
        auto metrics = runPath(strategies, pathSeed(path));
        for (size_t s = 0; s < strategies.size(); ++s) {
            results[s].push_back(metrics[s]);
        }
    }
    return results;
}

void MarketSimulator::exportTrajectoryToCsv(
    const std::vector<StepRecord>& trajectory,
    const std::string& csvPath) const {

    std::filesystem::path p(csvPath);
    if (p.has_parent_path()) {
        std::filesystem::create_directories(p.parent_path());
    }

    std::ofstream out(csvPath);
    if (!out.is_open()) {
        std::cerr << "Failed to open " << csvPath << " for writing!" << std::endl;
        return;
    }

    out << "step,time,mid_price,as_bid,as_ask,as_reservation,as_inventory,as_pnl,naive_bid,naive_ask,naive_inventory,naive_pnl\n";
    for (const auto& r : trajectory) {
        out << r.step << ","
            << r.time << ","
            << r.midPrice << ","
            << r.asBid << ","
            << r.asAsk << ","
            << r.asReservation << ","
            << r.asInventory << ","
            << r.asPnL << ","
            << r.naiveBid << ","
            << r.naiveAsk << ","
            << r.naiveInventory << ","
            << r.naivePnL << "\n";
    }
    std::cout << "Trajectory exported to " << csvPath << " (" << trajectory.size() << " steps)" << std::endl;
}

} // namespace lob
