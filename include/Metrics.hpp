#pragma once

#include <vector>
#include <cmath>
#include <numeric>
#include <algorithm>
#include <iostream>
#include <iomanip>
#include <string>

namespace lob {

struct LatencyStats {
    size_t count{0};
    double minNs{0.0};
    double maxNs{0.0};
    double meanNs{0.0};
    double p50Ns{0.0};
    double p90Ns{0.0};
    double p99Ns{0.0};
    double p999Ns{0.0};
    double throughputOpsPerSec{0.0};
    double totalElapsedSec{0.0};

    static LatencyStats calculate(std::vector<uint32_t>& latenciesNs, double totalElapsedSec) {
        LatencyStats stats;
        stats.count = latenciesNs.size();
        stats.totalElapsedSec = totalElapsedSec;

        if (stats.count == 0) return stats;

        std::sort(latenciesNs.begin(), latenciesNs.end());

        stats.minNs = latenciesNs.front();
        stats.maxNs = latenciesNs.back();

        double sum = 0;
        for (auto l : latenciesNs) sum += l;
        stats.meanNs = sum / stats.count;

        stats.p50Ns = latenciesNs[static_cast<size_t>(stats.count * 0.50)];
        stats.p90Ns = latenciesNs[static_cast<size_t>(stats.count * 0.90)];
        stats.p99Ns = latenciesNs[static_cast<size_t>(stats.count * 0.99)];
        stats.p999Ns = latenciesNs[static_cast<size_t>(stats.count * 0.999)];

        if (totalElapsedSec > 0) {
            stats.throughputOpsPerSec = stats.count / totalElapsedSec;
        }
        return stats;
    }

    void print(const std::string& title) const {
        std::cout << "\n=======================================================\n";
        std::cout << "  LATENCY & THROUGHPUT BENCHMARK: " << title << "\n";
        std::cout << "=======================================================\n";
        std::cout << "  Total Orders Processed : " << count << "\n";
        std::cout << "  Total Wall Time        : " << std::fixed << std::setprecision(4) << totalElapsedSec << " s\n";
        std::cout << "  Throughput             : " << std::fixed << std::setprecision(2)
                  << (throughputOpsPerSec / 1e6) << " Mops/sec ("
                  << std::setprecision(0) << throughputOpsPerSec << " ops/sec)\n";
        std::cout << "-------------------------------------------------------\n";
        std::cout << "  Min Latency            : " << std::fixed << std::setprecision(1) << minNs << " ns\n";
        std::cout << "  Mean Latency           : " << std::fixed << std::setprecision(1) << meanNs << " ns\n";
        std::cout << "  Median (p50)           : " << std::fixed << std::setprecision(1) << p50Ns << " ns\n";
        std::cout << "  p90 Latency            : " << std::fixed << std::setprecision(1) << p90Ns << " ns\n";
        std::cout << "  p99 Latency            : " << std::fixed << std::setprecision(1) << p99Ns << " ns\n";
        std::cout << "  p99.9 Latency          : " << std::fixed << std::setprecision(1) << p999Ns << " ns\n";
        std::cout << "  Max Latency            : " << std::fixed << std::setprecision(1) << maxNs << " ns\n";
        std::cout << "=======================================================\n";
    }
};

struct SimulationMetrics {
    std::string strategyName;
    double finalPnL{0.0};
    double meanPnL{0.0};
    double pnlStdDev{0.0};
    double sharpeRatio{0.0};
    double maxDrawdown{0.0};
    double meanInventory{0.0};
    double inventoryStdDev{0.0};
    int64_t minInventory{0};
    int64_t maxInventory{0};
    uint64_t totalFills{0};
    double totalVolumeTraded{0.0};

    static SimulationMetrics compute(
        const std::string& name,
        const std::vector<double>& pnlSeries,
        const std::vector<int64_t>& invSeries,
        uint64_t fills,
        double volume) {
        
        SimulationMetrics m;
        m.strategyName = name;
        m.totalFills = fills;
        m.totalVolumeTraded = volume;

        if (pnlSeries.empty()) return m;

        m.finalPnL = pnlSeries.back();

        // Calculate PnL steps (returns) for Sharpe Ratio
        std::vector<double> pnlSteps;
        pnlSteps.reserve(pnlSeries.size() - 1);
        double peak = pnlSeries[0];
        double maxDd = 0.0;

        for (size_t i = 1; i < pnlSeries.size(); ++i) {
            double step = pnlSeries[i] - pnlSeries[i - 1];
            pnlSteps.push_back(step);
            if (pnlSeries[i] > peak) {
                peak = pnlSeries[i];
            } else {
                double dd = peak - pnlSeries[i];
                if (dd > maxDd) maxDd = dd;
            }
        }
        m.maxDrawdown = maxDd;

        // Mean and std of PnL step returns
        if (!pnlSteps.empty()) {
            double sumSteps = std::accumulate(pnlSteps.begin(), pnlSteps.end(), 0.0);
            double meanStep = sumSteps / pnlSteps.size();

            double varStep = 0.0;
            for (double s : pnlSteps) {
                varStep += (s - meanStep) * (s - meanStep);
            }
            varStep /= pnlSteps.size();
            double stdStep = std::sqrt(varStep);

            // Sharpe = (mean / std) * sqrt(steps)
            if (stdStep > 1e-9) {
                m.sharpeRatio = (meanStep / stdStep) * std::sqrt(pnlSteps.size());
            } else {
                m.sharpeRatio = 0.0;
            }
        }

        // Inventory statistics
        if (!invSeries.empty()) {
            double invSum = 0.0;
            int64_t minI = invSeries[0];
            int64_t maxI = invSeries[0];
            for (auto q : invSeries) {
                invSum += q;
                if (q < minI) minI = q;
                if (q > maxI) maxI = q;
            }
            m.meanInventory = invSum / invSeries.size();
            m.minInventory = minI;
            m.maxInventory = maxI;

            double invVar = 0.0;
            for (auto q : invSeries) {
                double diff = q - m.meanInventory;
                invVar += diff * diff;
            }
            invVar /= invSeries.size();
            m.inventoryStdDev = std::sqrt(invVar);
        }

        return m;
    }

    void print() const {
        std::cout << "\n=======================================================\n";
        std::cout << "  MARKET MAKING PERFORMANCE: " << strategyName << "\n";
        std::cout << "=======================================================\n";
        std::cout << "  Final PnL              : $" << std::fixed << std::setprecision(2) << finalPnL << "\n";
        std::cout << "  Sharpe Ratio           : " << std::fixed << std::setprecision(3) << sharpeRatio << "\n";
        std::cout << "  Max Drawdown           : $" << std::fixed << std::setprecision(2) << maxDrawdown << "\n";
        std::cout << "-------------------------------------------------------\n";
        std::cout << "  Mean Inventory         : " << std::fixed << std::setprecision(2) << meanInventory << "\n";
        std::cout << "  Inventory Std Dev      : " << std::fixed << std::setprecision(2) << inventoryStdDev << "\n";
        std::cout << "  Inventory Range        : [" << minInventory << ", " << maxInventory << "]\n";
        std::cout << "-------------------------------------------------------\n";
        std::cout << "  Total Fills Executed   : " << totalFills << "\n";
        std::cout << "  Total Volume Traded    : " << std::setprecision(0) << totalVolumeTraded << " units\n";
        std::cout << "=======================================================\n";
    }
};

} // namespace lob
