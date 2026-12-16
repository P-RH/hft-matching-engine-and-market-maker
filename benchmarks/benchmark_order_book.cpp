// Order book benchmark.
//
// Methodology (see README "Benchmark methodology"):
//  * One synthetic workload is generated up front. Cancels only target orders
//    that are live at that moment, found by replaying the flow through a
//    reference book while generating it.
//  * Throughput is measured with no per-operation timing, over several
//    repetitions per book in alternating order, and reported as the median.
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

std::vector<BenchmarkOrder> generateWorkload(size_t orderCount, uint32_t seed, WorkloadStats& stats) {
    std::mt19937_64 rng(seed);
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
    Price mid = 10000; // $100.00 in cents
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
        mid = std::clamp<Price>(mid, 1000, 50000);

        double roll = typeDist(rng);
        const Side side = (sideDist(rng) == 0) ? Side::BUY : Side::SELL;
        const Quantity qty = qtyDist(rng);

        // 25% cancels, always of a currently live order. If nothing is live,
        // send a limit order instead.
        if (roll >= 0.60 && roll < 0.85 && live.empty()) roll = 0.0;

        if (roll < 0.60) {
            const OrderId oid = nextId++;
            const Price offset = spreadDist(rng);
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

std::string cell(const LatencyStats& s, double v) {
    char buf[32];
    if (s.nearResolution(v)) std::snprintf(buf, sizeof(buf), "%.1f*", v);
    else std::snprintf(buf, sizeof(buf), "%.1f", v);
    return buf;
}

void printLatencyTable(const std::string& title, const LatencyStats& m, const LatencyStats& f) {
    std::printf("\n  %s\n", title.c_str());
    std::printf("  %-14s %14s %14s %10s\n", "ns", "Map", "Fast", "Map/Fast");
    auto line = [&](const char* name, double a, double b) {
        std::printf("  %-14s %14s %14s %9.2fx\n", name, cell(m, a).c_str(), cell(f, b).c_str(), b > 0 ? a / b : 0.0);
    };
    line("mean", m.meanNs, f.meanNs);
    line("p50", m.p50Ns, f.p50Ns);
    line("p90", m.p90Ns, f.p90Ns);
    line("p99", m.p99Ns, f.p99Ns);
    line("p99.9", m.p999Ns, f.p999Ns);
    line("max", m.maxNs, f.maxNs);
}

} // namespace

int main(int argc, char* argv[]) {
    size_t orderCount = 2000000;
    size_t reps = 5;
    if (argc > 1) orderCount = std::stoull(argv[1]);
    if (argc > 2) reps = std::stoull(argv[2]);

    std::printf("=======================================================================\n");
    std::printf("  ORDER BOOK BENCHMARK: %zu synthetic orders, %zu throughput reps\n", orderCount, reps);
    std::printf("=======================================================================\n");

    WorkloadStats ws;
    const auto workload = generateWorkload(orderCount, 12345, ws);
    std::printf("  Workload: %zu limit, %zu cancel (all of live orders), %zu market, %zu IOC\n",
                ws.limits, ws.cancels, ws.markets, ws.iocs);
    std::printf("  Resting orders: %.0f on average, %zu at end (%zu bid / %zu ask levels at end)\n",
                ws.meanRestingOrders, ws.restingOrdersAtEnd, ws.bidLevelsAtEnd, ws.askLevelsAtEnd);

    const BookFactory makeMap = [] { return std::make_unique<MapOrderBook>(); };
    const BookFactory makeFast = [] { return std::make_unique<FastOrderBook>(); };

    size_t rejectedCancels = 0;
    if (!verify(makeMap, makeFast, workload, rejectedCancels)) {
        std::cerr << "Map and Fast books disagree on the workload; aborting.\n";
        return 1;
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

    std::printf("\n  THROUGHPUT (no per-op timing; median of %zu runs, [min, max])\n", reps);
    std::printf("  Map  : %7.2f Mops/s  [%.2f, %.2f]\n", mapT.medianMops, mapT.minMops, mapT.maxMops);
    std::printf("  Fast : %7.2f Mops/s  [%.2f, %.2f]\n", fastT.medianMops, fastT.minMops, fastT.maxMops);
    std::printf("  Speedup (ratio of medians): %.2fx\n", fastT.medianMops / mapT.medianMops);

    // Latency.
    const auto cal = timing::calibrate();
    std::printf("\n  LATENCY TIMER\n");
    std::printf("  Counter          : %s\n", cal.source);
    std::printf("  Tick length      : %.3f ns (resolution floor of per-op samples)\n", cal.nsPerTick);
    std::printf("  Read overhead    : %.1f ns (median back-to-back pair, subtracted)\n", cal.overheadNs);

    const auto mapL = perOpLatency(makeMap, workload, cal);
    const auto fastL = perOpLatency(makeFast, workload, cal);
    printLatencyTable("PER-OPERATION LATENCY (overhead subtracted)", mapL, fastL);

    constexpr size_t kBatch = 32;
    const auto mapB = batchedLatency(makeMap, workload, cal, kBatch);
    const auto fastB = batchedLatency(makeFast, workload, cal, kBatch);
    printLatencyTable("MEAN LATENCY PER OPERATION WITHIN BATCHES OF 32", mapB, fastB);
    std::printf("\n  * = within 4 timer ticks of zero; treat as an upper bound, not a measurement.\n");
    std::printf("=======================================================================\n");
    return 0;
}
