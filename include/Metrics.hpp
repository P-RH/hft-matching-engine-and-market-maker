#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <limits>
#include <numeric>
#include <string>
#include <vector>

namespace lob {

// Nearest-rank percentile of an already sorted sample, q in [0, 1].
template <typename T>
[[nodiscard]] inline double percentileSorted(const std::vector<T>& sorted, double q) {
    if (sorted.empty()) return 0.0;
    const double rank = std::ceil(q * static_cast<double>(sorted.size()));
    const size_t idx = static_cast<size_t>(std::clamp(rank, 1.0, static_cast<double>(sorted.size()))) - 1;
    return static_cast<double>(sorted[idx]);
}

// ---------------------------------------------------------------------------
// Benchmark statistics
// ---------------------------------------------------------------------------

// Per-sample latency distribution. Samples are in nanoseconds after timer
// overhead has been subtracted. `resolutionNs` is the length of one counter
// tick: values within a few ticks of it are quantised and should be read as
// "at or below this", not as exact numbers.
struct LatencyStats {
    size_t count{0};
    double minNs{0.0};
    double meanNs{0.0};
    double p50Ns{0.0};
    double p90Ns{0.0};
    double p99Ns{0.0};
    double p999Ns{0.0};
    double maxNs{0.0};
    double resolutionNs{0.0};

    static LatencyStats calculate(std::vector<double>& samplesNs, double resolutionNs) {
        LatencyStats s;
        s.count = samplesNs.size();
        s.resolutionNs = resolutionNs;
        if (s.count == 0) return s;
        std::sort(samplesNs.begin(), samplesNs.end());
        s.minNs = samplesNs.front();
        s.maxNs = samplesNs.back();
        s.meanNs = std::accumulate(samplesNs.begin(), samplesNs.end(), 0.0) / static_cast<double>(s.count);
        s.p50Ns = percentileSorted(samplesNs, 0.50);
        s.p90Ns = percentileSorted(samplesNs, 0.90);
        s.p99Ns = percentileSorted(samplesNs, 0.99);
        s.p999Ns = percentileSorted(samplesNs, 0.999);
        return s;
    }

    // True when a value is within 4 ticks of zero, i.e. too coarse to compare.
    [[nodiscard]] bool nearResolution(double ns) const noexcept {
        return ns < 4.0 * resolutionNs;
    }
};

// Summary of a statistic measured over several independent runs: median,
// mean, sample standard deviation, coefficient of variation and range.
struct RunStats {
    std::vector<double> runs;
    double median{0.0};
    double mean{0.0};
    double stddev{0.0}; // sample std (n - 1); 0 for a single run
    double min{0.0};
    double max{0.0};

    [[nodiscard]] double cv() const noexcept { return mean != 0.0 ? stddev / mean : 0.0; }

    static RunStats calculate(std::vector<double> values) {
        RunStats s;
        s.runs = values;
        if (values.empty()) return s;
        std::sort(values.begin(), values.end());
        const size_t n = values.size();
        s.min = values.front();
        s.max = values.back();
        s.median = (n % 2) ? values[n / 2] : 0.5 * (values[n / 2 - 1] + values[n / 2]);
        s.mean = std::accumulate(values.begin(), values.end(), 0.0) / static_cast<double>(n);
        if (n > 1) {
            double ss = 0.0;
            for (double v : values) ss += (v - s.mean) * (v - s.mean);
            s.stddev = std::sqrt(ss / static_cast<double>(n - 1));
        }
        return s;
    }
};

// Throughput over repeated, untimed-per-operation runs (Mops/s).
struct ThroughputStats {
    std::vector<double> mopsPerRun;
    double medianMops{0.0};
    double minMops{0.0};
    double maxMops{0.0};
    double meanMops{0.0};
    double stddevMops{0.0};

    [[nodiscard]] double cv() const noexcept { return meanMops != 0.0 ? stddevMops / meanMops : 0.0; }

    static ThroughputStats calculate(std::vector<double> runs) {
        const RunStats r = RunStats::calculate(std::move(runs));
        ThroughputStats s;
        s.mopsPerRun = r.runs;
        s.medianMops = r.median;
        s.minMops = r.min;
        s.maxMops = r.max;
        s.meanMops = r.mean;
        s.stddevMops = r.stddev;
        return s;
    }
};

// ---------------------------------------------------------------------------
// Market-making statistics
// ---------------------------------------------------------------------------

// Outcome of one strategy on one simulated path.
struct PathMetrics {
    double finalPnL{0.0};            // cash + inventory marked to final mid (no liquidation cost)
    double maxDrawdown{0.0};         // largest peak-to-trough fall of the PnL path
    double inventoryStdDev{0.0};     // std of inventory over time on this path
    int64_t terminalInventory{0};    // inventory left at T
    int64_t minInventory{0};
    int64_t maxInventory{0};
    uint64_t fills{0};
    double meanQuotedHalfSpread{0.0}; // average (ask - bid) / 2 actually quoted, after tick rounding

    static PathMetrics compute(const std::vector<double>& pnlSeries,
                               const std::vector<int64_t>& invSeries,
                               double sumQuotedHalfSpread,
                               uint64_t fills) {
        PathMetrics m;
        m.fills = fills;
        if (pnlSeries.empty()) return m;

        m.finalPnL = pnlSeries.back();
        double peak = pnlSeries.front();
        for (double v : pnlSeries) {
            peak = std::max(peak, v);
            m.maxDrawdown = std::max(m.maxDrawdown, peak - v);
        }

        const double n = static_cast<double>(invSeries.size());
        double sum = 0.0;
        m.minInventory = invSeries.front();
        m.maxInventory = invSeries.front();
        for (auto q : invSeries) {
            sum += static_cast<double>(q);
            m.minInventory = std::min(m.minInventory, q);
            m.maxInventory = std::max(m.maxInventory, q);
        }
        const double mean = sum / n;
        double var = 0.0;
        for (auto q : invSeries) {
            const double d = static_cast<double>(q) - mean;
            var += d * d;
        }
        m.inventoryStdDev = std::sqrt(var / n);
        m.terminalInventory = invSeries.back();
        m.meanQuotedHalfSpread = sumQuotedHalfSpread / static_cast<double>(pnlSeries.size());
        return m;
    }
};

// Statistics of a quantity across Monte Carlo paths.
struct SampleStats {
    double mean{0.0};
    double stdDev{0.0};   // sample standard deviation across paths
    double stdError{0.0}; // standard error of the mean
    double p05{0.0};
    double p50{0.0};
    double p95{0.0};

    static SampleStats of(std::vector<double> xs) {
        SampleStats s;
        const size_t n = xs.size();
        if (n == 0) return s;
        s.mean = std::accumulate(xs.begin(), xs.end(), 0.0) / static_cast<double>(n);
        if (n > 1) {
            double var = 0.0;
            for (double x : xs) var += (x - s.mean) * (x - s.mean);
            s.stdDev = std::sqrt(var / static_cast<double>(n - 1));
            s.stdError = s.stdDev / std::sqrt(static_cast<double>(n));
        }
        std::sort(xs.begin(), xs.end());
        s.p05 = percentileSorted(xs, 0.05);
        s.p50 = percentileSorted(xs, 0.50);
        s.p95 = percentileSorted(xs, 0.95);
        return s;
    }
};

// Ensemble summary of one strategy across all paths. Every figure here is an
// ensemble statistic; nothing is taken from a single path.
struct EnsembleSummary {
    std::string label;
    SampleStats pnl;               // terminal PnL across paths
    SampleStats inventoryStdDev;   // per-path inventory std, across paths
    SampleStats terminalInventory; // inventory at T, across paths
    SampleStats absTerminalInventory;
    SampleStats maxDrawdown;
    SampleStats fills;
    double meanQuotedHalfSpread{0.0};
    int64_t worstInventoryLow{0};  // most negative inventory seen on any path
    int64_t worstInventoryHigh{0}; // most positive inventory seen on any path

    // Mean / std of terminal PnL across paths. This is a per-horizon
    // risk-adjusted return, NOT an annualised Sharpe ratio: the simulated
    // horizon T has no calendar meaning.
    [[nodiscard]] double pnlToRisk() const noexcept {
        return pnl.stdDev > 0.0 ? pnl.mean / pnl.stdDev : 0.0;
    }

    static EnsembleSummary of(const std::string& label, const std::vector<PathMetrics>& paths) {
        EnsembleSummary e;
        e.label = label;
        std::vector<double> pnl, invStd, termInv, absTermInv, dd, fills;
        double hs = 0.0;
        e.worstInventoryLow = std::numeric_limits<int64_t>::max();
        e.worstInventoryHigh = std::numeric_limits<int64_t>::min();
        for (const auto& p : paths) {
            pnl.push_back(p.finalPnL);
            invStd.push_back(p.inventoryStdDev);
            termInv.push_back(static_cast<double>(p.terminalInventory));
            absTermInv.push_back(std::abs(static_cast<double>(p.terminalInventory)));
            dd.push_back(p.maxDrawdown);
            fills.push_back(static_cast<double>(p.fills));
            hs += p.meanQuotedHalfSpread;
            e.worstInventoryLow = std::min(e.worstInventoryLow, p.minInventory);
            e.worstInventoryHigh = std::max(e.worstInventoryHigh, p.maxInventory);
        }
        e.pnl = SampleStats::of(pnl);
        e.inventoryStdDev = SampleStats::of(invStd);
        e.terminalInventory = SampleStats::of(termInv);
        e.absTerminalInventory = SampleStats::of(absTermInv);
        e.maxDrawdown = SampleStats::of(dd);
        e.fills = SampleStats::of(fills);
        e.meanQuotedHalfSpread = paths.empty() ? 0.0 : hs / static_cast<double>(paths.size());
        return e;
    }
};

} // namespace lob
