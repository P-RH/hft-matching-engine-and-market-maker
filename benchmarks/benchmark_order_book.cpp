// Order book benchmark.
//
// Methodology (see README "Benchmark methodology"):
//  * Two synthetic workloads are generated up front: "near-touch" (new limits
//    1-10 ticks from mid, thin book) and "deep book" (limit distances drawn
//    from an exponential with a 400-tick mean, resting orders capped at
//    200,000, about 100,000 on average over thousands of levels). Cancels only target orders that are live at
//    that moment, found by replaying the flow through a reference book.
//  * A third scenario isolates the cost of opening a new price level behind
//    every existing one (the worst case for a sorted-list ladder).
//  * Throughput is measured with no per-operation timing, over several
//    repetitions per book in alternating order, and reported as the median
//    with mean, standard deviation, coefficient of variation and range.
//  * Latency passes are also repeated; each percentile is reported as the
//    median across runs with its [min, max] range.
//  * Latency is measured in a separate pass with the CPU's cycle counter
//    (see Timing.hpp). The counter's tick length and read overhead are
//    measured and printed; overhead is subtracted from every sample.
//  * A second latency pass times batches of 32 operations with one counter
//    read pair and reports the per-operation mean of each batch. Its numbers
//    stay meaningful when the counter is coarse (e.g. 41.7 ns on Apple
//    Silicon), at the cost of averaging away single-operation spikes.

#include "MapOrderBook.hpp"
#include "FastOrderBook.hpp"
#include "Metrics.hpp"
#include "Timing.hpp"
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <functional>
#include <iostream>
#include <memory>
#include <random>
#include <string>
#include <unordered_map>
#include <vector>

using namespace lob;

namespace {

struct BenchmarkOrder {
    OrderId id;
    Side side;
    OrderType type;
    Price price;
    Quantity qty;
};

struct WorkloadStats {
    size_t limits{0}, cancels{0}, markets{0}, iocs{0};
    size_t restingOrdersAtEnd{0};
    double meanRestingOrders{0.0}; // sampled every 1000 messages
    size_t bidLevelsAtEnd{0}, askLevelsAtEnd{0};
};

// Live-order set with O(1) insert, erase and uniform random pick.
class LiveSet {
public:
    void insert(OrderId id) {
        pos_[id] = ids_.size();
        ids_.push_back(id);
    }
    void erase(OrderId id) {
        auto it = pos_.find(id);
        if (it == pos_.end()) return;
        const size_t i = it->second;
        ids_[i] = ids_.back();
        pos_[ids_[i]] = i;
        ids_.pop_back();
        pos_.erase(it);
    }
    [[nodiscard]] bool empty() const noexcept { return ids_.empty(); }
    template <typename Rng>
    OrderId pick(Rng& rng) const {
        std::uniform_int_distribution<size_t> d(0, ids_.size() - 1);
        return ids_[d(rng)];
    }

private:
    std::vector<OrderId> ids_;
    std::unordered_map<OrderId, size_t> pos_;
};

struct WorkloadProfile {
    const char* name;
    bool deep;           // false: limits 1-10 ticks from mid; true: exponential distance, mean 400 ticks
    size_t targetLive;   // deep only: above this many resting orders, a limit becomes a cancel
};

std::vector<BenchmarkOrder> generateWorkload(size_t orderCount, uint32_t seed, const WorkloadProfile& profile, WorkloadStats& stats) {
    std::mt19937_64 rng(seed);
    std::exponential_distribution<double> deepOffset(1.0 / 400.0);
    std::uniform_real_distribution<double> typeDist(0.0, 1.0);
    std::uniform_int_distribution<int> sideDist(0, 1);
    std::normal_distribution<double> priceWalk(0.0, 2.0);
    std::uniform_int_distribution<Quantity> qtyDist(5, 50);
    std::uniform_int_distribution<Price> spreadDist(1, 10);

    std::vector<BenchmarkOrder> workload;
    workload.reserve(orderCount);

    // Replay through a reference book so we know which orders are still live.
    MapOrderBook ref;
    LiveSet live;
    // Near-touch: $100.00 in cents, as in earlier versions of this benchmark.
    // Deep: $1,000.00, so that offsets of thousands of ticks stay positive.
    Price mid = profile.deep ? 100000 : 10000;
    const Price midLo = profile.deep ? 60000 : 1000;
    const Price midHi = profile.deep ? 140000 : 50000;
    OrderId nextId = 1;

    auto dropFilledMakers = [&](const OrderResult& r) {
        for (const auto& t : r.trades) {
            if (!ref.hasOrder(t.makerOrderId)) live.erase(t.makerOrderId);
        }
    };

    double restingSum = 0.0;
    size_t restingSamples = 0;
    for (size_t i = 0; i < orderCount; ++i) {
        if (i % 1000 == 0) {
            restingSum += static_cast<double>(ref.getOrderCount());
            ++restingSamples;
        }
        mid += static_cast<Price>(priceWalk(rng));
        mid = std::clamp<Price>(mid, midLo, midHi);

        double roll = typeDist(rng);
        const Side side = (sideDist(rng) == 0) ? Side::BUY : Side::SELL;
        const Quantity qty = qtyDist(rng);

        // 25% cancels, always of a currently live order. If nothing is live,
        // send a limit order instead.
        if (roll >= 0.60 && roll < 0.85 && live.empty()) roll = 0.0;
        // Deep book: hold the resting order count near its target.
        if (profile.deep && roll < 0.60 && ref.getOrderCount() >= profile.targetLive) roll = 0.70;

        if (roll < 0.60) {
            const OrderId oid = nextId++;
            const Price offset = profile.deep
                ? 1 + std::min<Price>(static_cast<Price>(deepOffset(rng)), 50000)
                : spreadDist(rng);
            const Price p = std::max<Price>(1, side == Side::BUY ? mid - offset : mid + offset);
            workload.push_back({oid, side, OrderType::LIMIT, p, qty});
            auto r = ref.addLimitOrder(oid, side, p, qty);
            dropFilledMakers(r);
            if (ref.hasOrder(oid)) live.insert(oid);
            ++stats.limits;
        } else if (roll < 0.85) {
            const OrderId target = live.pick(rng);
            workload.push_back({target, side, OrderType::CANCEL, 0, 0});
            ref.cancelOrder(target);
            live.erase(target);
            ++stats.cancels;
        } else if (roll < 0.95) {
            const OrderId oid = nextId++;
            workload.push_back({oid, side, OrderType::MARKET, 0, qty});
            dropFilledMakers(ref.addMarketOrder(oid, side, qty));
            ++stats.markets;
        } else {
            const OrderId oid = nextId++;
            const Price offset = spreadDist(rng) / 2;
            const Price p = std::max<Price>(1, side == Side::BUY ? mid + offset : mid - offset);
            workload.push_back({oid, side, OrderType::IOC, p, qty});
            dropFilledMakers(ref.addIOCOrder(oid, side, p, qty));
            ++stats.iocs;
        }
    }

    stats.restingOrdersAtEnd = ref.getOrderCount();
    stats.meanRestingOrders = restingSamples ? restingSum / static_cast<double>(restingSamples) : 0.0;
    stats.bidLevelsAtEnd = ref.getBidDepth(1000000).size();
    stats.askLevelsAtEnd = ref.getAskDepth(1000000).size();
    return workload;
}

inline OrderStatus apply(IOrderBook& book, const BenchmarkOrder& o, Timestamp ts) {
    switch (o.type) {
        case OrderType::LIMIT: return book.addLimitOrder(o.id, o.side, o.price, o.qty, ts).status;
        case OrderType::MARKET: return book.addMarketOrder(o.id, o.side, o.qty, ts).status;
        case OrderType::IOC: return book.addIOCOrder(o.id, o.side, o.price, o.qty, ts).status;
        case OrderType::CANCEL: return book.cancelOrder(o.id, ts).status;
    }
    return OrderStatus::REJECTED;
}

using BookFactory = std::function<std::unique_ptr<IOrderBook>()>;

// Untimed correctness pass: both books must agree on every status, and every
// cancel must hit a live order.
bool verify(const BookFactory& a, const BookFactory& b, const std::vector<BenchmarkOrder>& w, size_t& rejectedCancels) {
    auto ba = a();
    auto bb = b();
    rejectedCancels = 0;
    for (size_t i = 0; i < w.size(); ++i) {
        const OrderStatus sa = apply(*ba, w[i], i);
        const OrderStatus sb = apply(*bb, w[i], i);
        if (sa != sb) {
            std::cerr << "Mismatch at op " << i << ": " << sa << " vs " << sb << "\n";
            return false;
        }
        if (w[i].type == OrderType::CANCEL && sa == OrderStatus::REJECTED) ++rejectedCancels;
    }
    return ba->getOrderCount() == bb->getOrderCount();
}

double throughputRun(const BookFactory& make, const std::vector<BenchmarkOrder>& w) {
    auto book = make();
    const auto start = std::chrono::steady_clock::now();
    for (size_t i = 0; i < w.size(); ++i) {
        apply(*book, w[i], i);
    }
    const auto end = std::chrono::steady_clock::now();
    return static_cast<double>(w.size()) / std::chrono::duration<double>(end - start).count() / 1e6;
}

LatencyStats perOpLatency(const BookFactory& make, const std::vector<BenchmarkOrder>& w, const timing::Calibration& cal) {
    auto book = make();
    std::vector<double> ns(w.size());
    for (size_t i = 0; i < w.size(); ++i) {
        const uint64_t t0 = timing::ticks();
        apply(*book, w[i], i);
        const uint64_t t1 = timing::ticks();
        ns[i] = std::max(0.0, static_cast<double>(t1 - t0) - cal.overheadTicks) * cal.nsPerTick;
    }
    return LatencyStats::calculate(ns, cal.nsPerTick);
}

LatencyStats batchedLatency(const BookFactory& make, const std::vector<BenchmarkOrder>& w, const timing::Calibration& cal, size_t batch) {
    auto book = make();
    std::vector<double> ns;
    ns.reserve(w.size() / batch);
    for (size_t i = 0; i + batch <= w.size(); i += batch) {
        const uint64_t t0 = timing::ticks();
        for (size_t j = i; j < i + batch; ++j) apply(*book, w[j], j);
        const uint64_t t1 = timing::ticks();
        ns.push_back(std::max(0.0, static_cast<double>(t1 - t0) - cal.overheadTicks) * cal.nsPerTick / static_cast<double>(batch));
    }
    return LatencyStats::calculate(ns, cal.nsPerTick / static_cast<double>(batch));
}

// ---------------------------------------------------------------------------
// Reporting
// ---------------------------------------------------------------------------

struct LatencyRuns {
    std::vector<LatencyStats> runs;
    [[nodiscard]] RunStats of(double LatencyStats::*field) const {
        std::vector<double> v;
        for (const auto& r : runs) v.push_back(r.*field);
        return RunStats::calculate(v);
    }
};

std::string latCell(const RunStats& r, double resolutionNs) {
    char buf[64];
    const char* star = r.median < 4.0 * resolutionNs ? "*" : "";
    if (r.runs.size() > 1) std::snprintf(buf, sizeof(buf), "%.1f%s [%.1f-%.1f]", r.median, star, r.min, r.max);
    else std::snprintf(buf, sizeof(buf), "%.1f%s", r.median, star);
    return buf;
}

void printLatencyTable(const std::string& title, const LatencyRuns& m, const LatencyRuns& f) {
    std::printf("\n  %s\n", title.c_str());
    std::printf("  %-8s %26s %26s %9s\n", "ns", "Map median [range]", "Fast median [range]", "Map/Fast");
    const double res = m.runs.front().resolutionNs;
    auto line = [&](const char* name, double LatencyStats::*field) {
        const RunStats a = m.of(field), b = f.of(field);
        std::printf("  %-8s %26s %26s %8.2fx\n", name, latCell(a, res).c_str(), latCell(b, res).c_str(),
                    b.median > 0 ? a.median / b.median : 0.0);
    };
    line("mean", &LatencyStats::meanNs);
    line("p50", &LatencyStats::p50Ns);
    line("p90", &LatencyStats::p90Ns);
    line("p99", &LatencyStats::p99Ns);
    line("p99.9", &LatencyStats::p999Ns);
    line("max", &LatencyStats::maxNs);
}

void printThroughput(const char* name, const ThroughputStats& t) {
    std::printf("  %-5s: median %6.2f Mops/s | mean %6.2f +/- %.2f (sd), CV %4.1f%% | range [%.2f, %.2f]\n",
                name, t.medianMops, t.meanMops, t.stddevMops, 100.0 * t.cv(), t.minMops, t.maxMops);
}

// Speedup per repetition (Fast / Map from the same repetition), so the spread
// of the ratio reflects run-to-run noise rather than the two books' ranges.
RunStats pairedSpeedup(const ThroughputStats& map, const ThroughputStats& fast) {
    std::vector<double> r;
    for (size_t i = 0; i < map.mopsPerRun.size() && i < fast.mopsPerRun.size(); ++i) {
        r.push_back(fast.mopsPerRun[i] / map.mopsPerRun[i]);
    }
    return RunStats::calculate(r);
}

// ---------------------------------------------------------------------------
// Scenarios
// ---------------------------------------------------------------------------

bool runWorkloadScenario(const WorkloadProfile& profile, size_t orderCount, size_t reps, size_t latReps,
                         const timing::Calibration& cal) {
    std::printf("\n-----------------------------------------------------------------------\n");
    std::printf("  SCENARIO: %s\n", profile.name);
    std::printf("-----------------------------------------------------------------------\n");

    WorkloadStats ws;
    const auto workload = generateWorkload(orderCount, 12345, profile, ws);
    std::printf("  Workload: %zu limit, %zu cancel (all of live orders), %zu market, %zu IOC\n",
                ws.limits, ws.cancels, ws.markets, ws.iocs);
    std::printf("  Resting orders: %.0f on average, %zu at end (%zu bid / %zu ask levels at end)\n",
                ws.meanRestingOrders, ws.restingOrdersAtEnd, ws.bidLevelsAtEnd, ws.askLevelsAtEnd);

    const BookFactory makeMap = [] { return std::make_unique<MapOrderBook>(); };
    const BookFactory makeFast = [] { return std::make_unique<FastOrderBook>(); };

    size_t rejectedCancels = 0;
    if (!verify(makeMap, makeFast, workload, rejectedCancels)) {
        std::cerr << "Map and Fast books disagree on the workload; aborting.\n";
        return false;
    }
    std::printf("  Verified: both books give identical results; %zu of %zu cancels rejected\n",
                rejectedCancels, ws.cancels);

    // Throughput: warm up once per book, then alternate order each repetition.
    throughputRun(makeMap, workload);
    throughputRun(makeFast, workload);
    std::vector<double> mapRuns, fastRuns;
    for (size_t r = 0; r < reps; ++r) {
        if (r % 2 == 0) {
            mapRuns.push_back(throughputRun(makeMap, workload));
            fastRuns.push_back(throughputRun(makeFast, workload));
        } else {
            fastRuns.push_back(throughputRun(makeFast, workload));
            mapRuns.push_back(throughputRun(makeMap, workload));
        }
    }
    const auto mapT = ThroughputStats::calculate(mapRuns);
    const auto fastT = ThroughputStats::calculate(fastRuns);
    const auto speed = pairedSpeedup(mapT, fastT);

    std::printf("\n  THROUGHPUT (no per-op timing, %zu runs per book)\n", reps);
    printThroughput("Map", mapT);
    printThroughput("Fast", fastT);
    std::printf("  Speedup Fast/Map, paired by run: median %.2fx, range [%.2f, %.2f]\n",
                speed.median, speed.min, speed.max);

    // Latency, repeated, alternating book order.
    LatencyRuns mapL, fastL, mapB, fastB;
    constexpr size_t kBatch = 32;
    for (size_t r = 0; r < latReps; ++r) {
        if (r % 2 == 0) {
            mapL.runs.push_back(perOpLatency(makeMap, workload, cal));
            fastL.runs.push_back(perOpLatency(makeFast, workload, cal));
            mapB.runs.push_back(batchedLatency(makeMap, workload, cal, kBatch));
            fastB.runs.push_back(batchedLatency(makeFast, workload, cal, kBatch));
        } else {
            fastL.runs.push_back(perOpLatency(makeFast, workload, cal));
            mapL.runs.push_back(perOpLatency(makeMap, workload, cal));
            fastB.runs.push_back(batchedLatency(makeFast, workload, cal, kBatch));
            mapB.runs.push_back(batchedLatency(makeMap, workload, cal, kBatch));
        }
    }
    char title[128];
    std::snprintf(title, sizeof(title), "PER-OPERATION LATENCY (overhead subtracted; %zu runs)", latReps);
    printLatencyTable(title, mapL, fastL);
    std::snprintf(title, sizeof(title), "MEAN LATENCY PER OPERATION WITHIN BATCHES OF %zu (%zu runs)", kBatch, latReps);
    printLatencyTable(title, mapB, fastB);
    return true;
}

// Opens `levels` bid levels, each one tick worse than the last, so every new
// level goes behind all existing ones; then the same for asks. Returns mean
// ns per insert.
double deepLevelInsertRun(const BookFactory& make, size_t levels) {
    auto book = make();
    const Price top = 500000;
    const auto start = std::chrono::steady_clock::now();
    OrderId id = 1;
    for (size_t i = 0; i < levels; ++i) {
        book->addLimitOrder(id++, Side::BUY, top - static_cast<Price>(i), 1);
    }
    for (size_t i = 0; i < levels; ++i) {
        book->addLimitOrder(id++, Side::SELL, top + 1 + static_cast<Price>(i), 1);
    }
    const auto end = std::chrono::steady_clock::now();
    if (book->getOrderCount() != 2 * levels) std::abort();
    return std::chrono::duration<double, std::nano>(end - start).count() / static_cast<double>(2 * levels);
}

void runLevelInsertScenario(size_t levels, size_t reps) {
    std::printf("\n-----------------------------------------------------------------------\n");
    std::printf("  SCENARIO: worst-case level insert (%zu bid + %zu ask levels, each behind all others)\n", levels, levels);
    std::printf("-----------------------------------------------------------------------\n");
    const BookFactory makeMap = [] { return std::make_unique<MapOrderBook>(); };
    const BookFactory makeFast = [] { return std::make_unique<FastOrderBook>(); };
    deepLevelInsertRun(makeMap, levels);
    deepLevelInsertRun(makeFast, levels);
    std::vector<double> m, f;
    for (size_t r = 0; r < reps; ++r) {
        if (r % 2 == 0) { m.push_back(deepLevelInsertRun(makeMap, levels)); f.push_back(deepLevelInsertRun(makeFast, levels)); }
        else { f.push_back(deepLevelInsertRun(makeFast, levels)); m.push_back(deepLevelInsertRun(makeMap, levels)); }
    }
    const auto ms = RunStats::calculate(m), fs = RunStats::calculate(f);
    std::printf("  Map  : median %8.1f ns/insert | mean %.1f +/- %.1f | range [%.1f, %.1f]\n", ms.median, ms.mean, ms.stddev, ms.min, ms.max);
    std::printf("  Fast : median %8.1f ns/insert | mean %.1f +/- %.1f | range [%.1f, %.1f]\n", fs.median, fs.mean, fs.stddev, fs.min, fs.max);
    std::printf("  Map/Fast (ratio of medians): %.2fx\n", ms.median / fs.median);
}

} // namespace

int main(int argc, char* argv[]) {
    size_t orderCount = 2000000;
    size_t reps = 5;
    size_t latReps = 3;
    if (argc > 1) orderCount = std::stoull(argv[1]);
    if (argc > 2) reps = std::stoull(argv[2]);
    if (argc > 3) latReps = std::stoull(argv[3]);
    if (reps == 0 || latReps == 0) {
        std::cerr << "usage: benchmark_order_book [orders] [throughput reps >= 1] [latency reps >= 1]\n";
        return 2;
    }

    std::printf("=======================================================================\n");
    std::printf("  ORDER BOOK BENCHMARK: %zu orders per workload, %zu throughput reps, %zu latency reps\n",
                orderCount, reps, latReps);
    std::printf("=======================================================================\n");

    const auto cal = timing::calibrate();
    std::printf("  Latency counter  : %s\n", cal.source);
    std::printf("  Tick length      : %.3f ns (resolution floor of per-op samples)\n", cal.nsPerTick);
    std::printf("  Read overhead    : %.1f ns (median back-to-back pair, subtracted)\n", cal.overheadNs);

    const WorkloadProfile nearTouch{"near-touch flow (limits 1-10 ticks from mid)", false, 0};
    const WorkloadProfile deep{"deep book (limit distance ~ Exp(mean 400 ticks), resting orders capped at 200k)", true, 200000};
    if (!runWorkloadScenario(nearTouch, orderCount, reps, latReps, cal)) return 1;
    if (!runWorkloadScenario(deep, orderCount, reps, latReps, cal)) return 1;
    runLevelInsertScenario(20000, reps);

    std::printf("\n  * = median within 4 timer ticks of zero; treat as an upper bound, not a measurement.\n");
    std::printf("=======================================================================\n");
    return 0;
}
