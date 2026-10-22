#include "Simulation.hpp"
#include <cmath>
#include <iostream>
#include <iomanip>
#include <fstream>
#include <filesystem>

namespace lob {

SimulationResult MarketSimulator::runSinglePath(
    AvellanedaStoikovMarketMaker& asMM,
    NaiveFixedSpreadMarketMaker& naiveMM,
    uint32_t pathSeed) const {

    asMM.reset();
    naiveMM.reset();

    std::mt19937_64 rng(pathSeed);
    std::normal_distribution<double> normDist(0.0, 1.0);
    std::uniform_real_distribution<double> unifDist(0.0, 1.0);

    double dt = config_.T / static_cast<double>(config_.numSteps);
    double sqrtDt = std::sqrt(dt);
    double currentPrice = config_.initialPrice;

    std::vector<StepRecord> trajectory;
    trajectory.reserve(config_.numSteps);

    std::vector<double> asPnlSeries;
    std::vector<int64_t> asInvSeries;
    asPnlSeries.reserve(config_.numSteps);
    asInvSeries.reserve(config_.numSteps);

    std::vector<double> naivePnlSeries;
    std::vector<int64_t> naiveInvSeries;
    naivePnlSeries.reserve(config_.numSteps);
    naiveInvSeries.reserve(config_.numSteps);

    for (size_t step = 0; step < config_.numSteps; ++step) {
        double t = static_cast<double>(step) * dt;
        double tau = (config_.T - t) / config_.T;

        // 1. Compute current quotes for both market makers
        MMQuote asQuote = asMM.computeQuotes(currentPrice, tau);
        MMQuote naiveQuote = naiveMM.computeQuotes(currentPrice, tau);

        // Record current state before fills
        StepRecord rec;
        rec.step = step;
        rec.time = t;
        rec.midPrice = currentPrice;

        rec.asBid = static_cast<double>(asQuote.bidPrice) * config_.tickSize;
        rec.asAsk = static_cast<double>(asQuote.askPrice) * config_.tickSize;
        rec.asReservation = asQuote.reservationPrice;
        rec.asInventory = asMM.inventory();
        rec.asPnL = asMM.pnl(currentPrice);

        rec.naiveBid = static_cast<double>(naiveQuote.bidPrice) * config_.tickSize;
        rec.naiveAsk = static_cast<double>(naiveQuote.askPrice) * config_.tickSize;
        rec.naiveInventory = naiveMM.inventory();
        rec.naivePnL = naiveMM.pnl(currentPrice);

        trajectory.push_back(rec);
        asPnlSeries.push_back(rec.asPnL);
        asInvSeries.push_back(rec.asInventory);
        naivePnlSeries.push_back(rec.naivePnL);
        naiveInvSeries.push_back(rec.naiveInventory);

        // 2. Poisson Order Arrival & Fill Evaluation
        // Common uniform random draws for arrival events to ensure fair comparison
        double uAsk = unifDist(rng);
        double uBid = unifDist(rng);

        // Avellaneda-Stoikov Quote Fills:
        double deltaAskAS = rec.asAsk - currentPrice;
        double deltaBidAS = currentPrice - rec.asBid;

        double lambdaAskAS = config_.A * std::exp(-config_.k * std::max(deltaAskAS, 0.0));
        double lambdaBidAS = config_.A * std::exp(-config_.k * std::max(deltaBidAS, 0.0));

        double pFillAskAS = 1.0 - std::exp(-lambdaAskAS * dt);
        double pFillBidAS = 1.0 - std::exp(-lambdaBidAS * dt);

        if (asQuote.askQty > 0 && uAsk < pFillAskAS) {
            asMM.onFill(Side::SELL, asQuote.askPrice, 1);
        }
        if (asQuote.bidQty > 0 && uBid < pFillBidAS) {
            asMM.onFill(Side::BUY, asQuote.bidPrice, 1);
        }

        // Naive Fixed-Spread Quote Fills:
        double deltaAskNaive = rec.naiveAsk - currentPrice;
        double deltaBidNaive = currentPrice - rec.naiveBid;

        double lambdaAskNaive = config_.A * std::exp(-config_.k * std::max(deltaAskNaive, 0.0));
        double lambdaBidNaive = config_.A * std::exp(-config_.k * std::max(deltaBidNaive, 0.0));

        double pFillAskNaive = 1.0 - std::exp(-lambdaAskNaive * dt);
        double pFillBidNaive = 1.0 - std::exp(-lambdaBidNaive * dt);

        if (naiveQuote.askQty > 0 && uAsk < pFillAskNaive) {
            naiveMM.onFill(Side::SELL, naiveQuote.askPrice, 1);
        }
        if (naiveQuote.bidQty > 0 && uBid < pFillBidNaive) {
            naiveMM.onFill(Side::BUY, naiveQuote.bidPrice, 1);
        }

        // 3. Asset price moves according to arithmetic Brownian motion: dS = sigma * dW
        double dW = sqrtDt * normDist(rng);
        currentPrice += config_.sigma * dW;
        if (currentPrice < 1.0) currentPrice = 1.0;
    }

    SimulationResult result;
    result.trajectory = std::move(trajectory);
    result.asMetrics = SimulationMetrics::compute(
        asMM.name(), asPnlSeries, asInvSeries, asMM.fillCount(), asMM.volumeTraded());
    result.naiveMetrics = SimulationMetrics::compute(
        naiveMM.name(), naivePnlSeries, naiveInvSeries, naiveMM.fillCount(), naiveMM.volumeTraded());

    return result;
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

void MarketSimulator::runMonteCarlo(
    size_t numPaths,
    const std::string& csvOutputPath) const {

    std::filesystem::path p(csvOutputPath);
    if (p.has_parent_path()) {
        std::filesystem::create_directories(p.parent_path());
    }

    std::ofstream out(csvOutputPath);
    if (!out.is_open()) {
        std::cerr << "Failed to open " << csvOutputPath << " for writing!" << std::endl;
        return;
    }

    out << "path_id,as_pnl,as_sharpe,as_max_dd,as_inv_mean,as_inv_std,as_inv_min,as_inv_max,as_fills,"
        << "naive_pnl,naive_sharpe,naive_max_dd,naive_inv_mean,naive_inv_std,naive_inv_min,naive_inv_max,naive_fills\n";

    AvellanedaStoikovMarketMaker asMM;
    NaiveFixedSpreadMarketMaker naiveMM;

    double sumAsPnl = 0, sumNaivePnl = 0;
    double sumAsSharpe = 0, sumNaiveSharpe = 0;
    double sumAsInvStd = 0, sumNaiveInvStd = 0;

    std::cout << "Running Monte Carlo simulation (" << numPaths << " paths)..." << std::endl;

    for (size_t path = 0; path < numPaths; ++path) {
        uint32_t pathSeed = config_.seed + static_cast<uint32_t>(path) * 1013;
        SimulationResult res = runSinglePath(asMM, naiveMM, pathSeed);

        sumAsPnl += res.asMetrics.finalPnL;
        sumNaivePnl += res.naiveMetrics.finalPnL;
        sumAsSharpe += res.asMetrics.sharpeRatio;
        sumNaiveSharpe += res.naiveMetrics.sharpeRatio;
        sumAsInvStd += res.asMetrics.inventoryStdDev;
        sumNaiveInvStd += res.naiveMetrics.inventoryStdDev;

        out << path << ","
            << res.asMetrics.finalPnL << ","
            << res.asMetrics.sharpeRatio << ","
            << res.asMetrics.maxDrawdown << ","
            << res.asMetrics.meanInventory << ","
            << res.asMetrics.inventoryStdDev << ","
            << res.asMetrics.minInventory << ","
            << res.asMetrics.maxInventory << ","
            << res.asMetrics.totalFills << ","
            << res.naiveMetrics.finalPnL << ","
            << res.naiveMetrics.sharpeRatio << ","
            << res.naiveMetrics.maxDrawdown << ","
            << res.naiveMetrics.meanInventory << ","
            << res.naiveMetrics.inventoryStdDev << ","
            << res.naiveMetrics.minInventory << ","
            << res.naiveMetrics.maxInventory << ","
            << res.naiveMetrics.totalFills << "\n";
    }

    std::cout << "Monte Carlo complete. Results saved to " << csvOutputPath << std::endl;
    std::cout << "\n=======================================================\n";
    std::cout << "       MONTE CARLO SUMMARY (" << numPaths << " PATHS ENSEMBLE)        \n";
    std::cout << "=======================================================\n";
    std::cout << std::left << std::setw(26) << "Metric (Mean across paths)"
              << std::right << std::setw(16) << "Avellaneda-Stoikov"
              << std::setw(16) << "Naive Fixed"
              << std::setw(14) << "Advantage" << "\n";
    std::cout << "-------------------------------------------------------\n";

    double meanAsPnl = sumAsPnl / numPaths;
    double meanNaivePnl = sumNaivePnl / numPaths;
    double meanAsSharpe = sumAsSharpe / numPaths;
    double meanNaiveSharpe = sumNaiveSharpe / numPaths;
    double meanAsInvStd = sumAsInvStd / numPaths;
    double meanNaiveInvStd = sumNaiveInvStd / numPaths;

    std::cout << std::left << std::setw(26) << "Mean Final PnL ($)"
              << std::right << std::setw(16) << std::fixed << std::setprecision(2) << meanAsPnl
              << std::setw(16) << meanNaivePnl
              << std::setw(14) << (meanAsPnl - meanNaivePnl > 0 ? "+$" + std::to_string(meanAsPnl - meanNaivePnl).substr(0, 5) : "-") << "\n";

    std::cout << std::left << std::setw(26) << "Mean Sharpe Ratio"
              << std::right << std::setw(16) << std::fixed << std::setprecision(2) << meanAsSharpe
              << std::setw(16) << meanNaiveSharpe
              << std::setw(14) << (meanAsSharpe > meanNaiveSharpe ? "+" + std::to_string(meanAsSharpe - meanNaiveSharpe).substr(0, 4) : "-") << "\n";

    std::cout << std::left << std::setw(26) << "Mean Inventory Std Dev"
              << std::right << std::setw(16) << std::fixed << std::setprecision(2) << meanAsInvStd
              << std::setw(16) << meanNaiveInvStd
              << std::setw(14) << std::to_string((1.0 - meanAsInvStd / meanNaiveInvStd) * 100.0).substr(0, 4) + "% lower" << "\n";

    std::cout << "=======================================================\n";
}

} // namespace lob
