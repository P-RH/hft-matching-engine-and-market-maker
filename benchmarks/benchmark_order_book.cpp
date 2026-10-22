#include "MapOrderBook.hpp"
#include "FastOrderBook.hpp"
#include "Metrics.hpp"
#include <iostream>
#include <vector>
#include <random>
#include <chrono>
#include <deque>
#include <iomanip>

using namespace lob;

struct BenchmarkOrder {
    OrderId id;
    Side side;
    OrderType type;
    Price price;
    Quantity qty;
    OrderId cancelTargetId; // For CANCEL type
};

std::vector<BenchmarkOrder> generateWorkload(size_t orderCount, uint32_t seed = 42) {
    std::cout << "Generating " << orderCount << " synthetic orders for benchmark..." << std::endl;
    std::mt19937_64 rng(seed);
    std::uniform_real_distribution<double> typeDist(0.0, 1.0);
    std::uniform_int_distribution<int> sideDist(0, 1);
    std::normal_distribution<double> priceWalk(0.0, 2.0);
    std::uniform_int_distribution<Quantity> qtyDist(5, 50);
    std::uniform_int_distribution<Price> spreadDist(1, 10);

    std::vector<BenchmarkOrder> workload;
    workload.reserve(orderCount);

    std::deque<OrderId> activeOrderIds;
    Price currentMidPrice = 10000; // $100.00 in cents
    OrderId nextId = 1;

    for (size_t i = 0; i < orderCount; ++i) {
        // Stochastic mid price drift
        currentMidPrice += static_cast<Price>(priceWalk(rng));
        if (currentMidPrice < 1000) currentMidPrice = 1000;
        if (currentMidPrice > 50000) currentMidPrice = 50000;

        double roll = typeDist(rng);
        Side side = (sideDist(rng) == 0) ? Side::BUY : Side::SELL;
        Quantity qty = qtyDist(rng);

        if (roll < 0.60) {
            // 60% Limit Order
            OrderId oid = nextId++;
            Price offset = spreadDist(rng);
            Price p = (side == Side::BUY) ? (currentMidPrice - offset) : (currentMidPrice + offset);
            if (p <= 0) p = 1;

            workload.push_back({
                .id = oid,
                .side = side,
                .type = OrderType::LIMIT,
                .price = p,
                .qty = qty,
                .cancelTargetId = 0
            });
            activeOrderIds.push_back(oid);
            if (activeOrderIds.size() > 50000) {
                activeOrderIds.pop_front();
            }
        } else if (roll < 0.85) {
            // 25% Cancel Order
            OrderId cancelTarget = 0;
            if (!activeOrderIds.empty()) {
                std::uniform_int_distribution<size_t> pick(0, activeOrderIds.size() - 1);
                cancelTarget = activeOrderIds[pick(rng)];
            } else {
                cancelTarget = nextId++;
            }
            workload.push_back({
                .id = nextId++,
                .side = side,
                .type = OrderType::CANCEL,
                .price = 0,
                .qty = 0,
                .cancelTargetId = cancelTarget
            });
        } else if (roll < 0.95) {
            // 10% Market Order
            workload.push_back({
                .id = nextId++,
                .side = side,
                .type = OrderType::MARKET,
                .price = 0,
                .qty = qty,
                .cancelTargetId = 0
            });
        } else {
            // 5% IOC Order
            OrderId oid = nextId++;
            Price offset = spreadDist(rng) / 2;
            Price p = (side == Side::BUY) ? (currentMidPrice + offset) : (currentMidPrice - offset);
            if (p <= 0) p = 1;

            workload.push_back({
                .id = oid,
                .side = side,
                .type = OrderType::IOC,
                .price = p,
                .qty = qty,
                .cancelTargetId = 0
            });
        }
    }

    std::cout << "Synthetic workload ready with " << workload.size() << " orders.\n" << std::endl;
    return workload;
}

LatencyStats runBenchmark(IOrderBook& book, const std::vector<BenchmarkOrder>& workload, const std::string& name) {
    std::cout << "Starting benchmark run for: " << name << "..." << std::endl;
    book.clear();

    std::vector<uint32_t> latenciesNs;
    latenciesNs.resize(workload.size());

    auto totalStart = std::chrono::high_resolution_clock::now();

    for (size_t i = 0; i < workload.size(); ++i) {
        const auto& order = workload[i];

        auto start = std::chrono::high_resolution_clock::now();

        switch (order.type) {
            case OrderType::LIMIT:
                book.addLimitOrder(order.id, order.side, order.price, order.qty, i);
                break;
            case OrderType::MARKET:
                book.addMarketOrder(order.id, order.side, order.qty, i);
                break;
            case OrderType::IOC:
                book.addIOCOrder(order.id, order.side, order.price, order.qty, i);
                break;
            case OrderType::CANCEL:
                book.cancelOrder(order.cancelTargetId, i);
                break;
        }

        auto end = std::chrono::high_resolution_clock::now();
        uint32_t ns = static_cast<uint32_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(end - start).count());
        latenciesNs[i] = ns;
    }

    auto totalEnd = std::chrono::high_resolution_clock::now();
    double totalSec = std::chrono::duration<double>(totalEnd - totalStart).count();

    auto stats = LatencyStats::calculate(latenciesNs, totalSec);
    stats.print(name);
    return stats;
}

int main(int argc, char* argv[]) {
    size_t orderCount = 2000000; // 2 million orders
    if (argc > 1) {
        orderCount = std::stoull(argv[1]);
    }

    std::cout << "=======================================================" << std::endl;
    std::cout << "   HIGH-FREQUENCY LIMIT ORDER BOOK BENCHMARK SUITE     " << std::endl;
    std::cout << "   Replaying " << orderCount << " Synthetic Orders (LIMIT/MKT/IOC/CANCEL)" << std::endl;
    std::cout << "=======================================================\n" << std::endl;

    auto workload = generateWorkload(orderCount, 12345);

    // Warm-up
    {
        std::cout << "Warming up CPU and caches..." << std::endl;
        MapOrderBook warmupMap;
        FastOrderBook warmupFast(4);
        std::vector<BenchmarkOrder> warmupBatch(workload.begin(), workload.begin() + std::min<size_t>(50000, workload.size()));
        for (const auto& o : warmupBatch) {
            if (o.type == OrderType::LIMIT) {
                warmupMap.addLimitOrder(o.id, o.side, o.price, o.qty);
                warmupFast.addLimitOrder(o.id, o.side, o.price, o.qty);
            }
        }
        std::cout << "Warm-up complete.\n" << std::endl;
    }

    // Benchmark 1: Baseline MapOrderBook
    MapOrderBook mapBook;
    LatencyStats mapStats = runBenchmark(mapBook, workload, "Baseline (std::map + std::list + std::unordered_map)");

    // Benchmark 2: Optimized FastOrderBook
    FastOrderBook fastBook(4);
    LatencyStats fastStats = runBenchmark(fastBook, workload, "Optimized (MemoryPool + Intrusive FIFO + Chunked Ladder + FlatHash)");

    // Comparison summary
    std::cout << "\n=======================================================\n";
    std::cout << "           BEFORE vs AFTER OPTIMIZATION REPORT          \n";
    std::cout << "=======================================================\n";
    std::cout << std::left << std::setw(24) << "Metric"
              << std::right << std::setw(16) << "Baseline (Map)"
              << std::setw(18) << "Optimized (Fast)"
              << std::setw(16) << "Improvement" << "\n";
    std::cout << "-------------------------------------------------------\n";

    double speedup = fastStats.throughputOpsPerSec / mapStats.throughputOpsPerSec;
    double meanRed = (1.0 - fastStats.meanNs / mapStats.meanNs) * 100.0;
    double p50Red = (1.0 - fastStats.p50Ns / mapStats.p50Ns) * 100.0;
    double p90Red = (1.0 - fastStats.p90Ns / mapStats.p90Ns) * 100.0;
    double p99Red = (1.0 - fastStats.p99Ns / mapStats.p99Ns) * 100.0;
    double p999Red = (1.0 - fastStats.p999Ns / mapStats.p999Ns) * 100.0;

    std::cout << std::left << std::setw(24) << "Throughput (Mops/s)"
              << std::right << std::setw(14) << std::fixed << std::setprecision(2) << (mapStats.throughputOpsPerSec / 1e6)
              << std::setw(18) << (fastStats.throughputOpsPerSec / 1e6)
              << std::setw(15) << speedup << "x faster\n";

    std::cout << std::left << std::setw(24) << "Mean Latency (ns)"
              << std::right << std::setw(14) << std::fixed << std::setprecision(1) << mapStats.meanNs
              << std::setw(18) << fastStats.meanNs
              << std::setw(14) << meanRed << " % drop\n";

    std::cout << std::left << std::setw(24) << "Median (p50) (ns)"
              << std::right << std::setw(14) << mapStats.p50Ns
              << std::setw(18) << fastStats.p50Ns
              << std::setw(14) << p50Red << " % drop\n";

    std::cout << std::left << std::setw(24) << "p90 Latency (ns)"
              << std::right << std::setw(14) << mapStats.p90Ns
              << std::setw(18) << fastStats.p90Ns
              << std::setw(14) << p90Red << " % drop\n";

    std::cout << std::left << std::setw(24) << "p99 Latency (ns)"
              << std::right << std::setw(14) << mapStats.p99Ns
              << std::setw(18) << fastStats.p99Ns
              << std::setw(14) << p99Red << " % drop\n";

    std::cout << std::left << std::setw(24) << "p99.9 Latency (ns)"
              << std::right << std::setw(14) << mapStats.p999Ns
              << std::setw(18) << fastStats.p999Ns
              << std::setw(14) << p999Red << " % drop\n";

    std::cout << "=======================================================\n";
    return 0;
}
