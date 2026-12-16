#pragma once

// Low-overhead timestamp counter used by the latency benchmark.
//
// std::chrono::high_resolution_clock is too coarse for single-operation
// timing on some platforms (on Apple Silicon it ticks at 24 MHz, about
// 41.7 ns, which is longer than most order-book operations). This header reads
// the CPU's own counter where one is available, calibrates it against
// steady_clock, and measures the cost of reading it, so that the benchmark
// can subtract that cost and say how fine-grained its numbers really are.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <vector>

#if defined(__x86_64__) || defined(_M_X64)
#include <x86intrin.h>
#endif

namespace lob::timing {

// Raw counter value. Units are "ticks"; use Calibration::nsPerTick to convert.
inline uint64_t ticks() noexcept {
    std::atomic_signal_fence(std::memory_order_seq_cst); // keep the compiler from moving work across the read
#if defined(__x86_64__) || defined(_M_X64)
    unsigned aux;
    uint64_t t = __rdtscp(&aux); // waits for earlier instructions to finish
#elif defined(__aarch64__)
    uint64_t t;
    asm volatile("isb\n\tmrs %0, cntvct_el0" : "=r"(t) : : "memory");
#else
    uint64_t t = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
#endif
    std::atomic_signal_fence(std::memory_order_seq_cst);
    return t;
}

inline const char* counterName() noexcept {
#if defined(__x86_64__) || defined(_M_X64)
    return "rdtscp (x86 TSC)";
#elif defined(__aarch64__)
    return "cntvct_el0 (ARM generic timer)";
#else
    return "std::chrono::steady_clock";
#endif
}

struct Calibration {
    double nsPerTick{1.0};     // length of one counter tick: the resolution floor
    double overheadTicks{0.0}; // median cost of two back-to-back reads (subtracted from samples)
    double overheadNs{0.0};
    const char* source{counterName()};
};

// Measures tick length against steady_clock over ~200 ms of busy-waiting,
// and timer overhead as the median of many back-to-back reads.
inline Calibration calibrate() {
    Calibration c;

    using clock = std::chrono::steady_clock;
    const auto wallStart = clock::now();
    const uint64_t tickStart = ticks();
    while (clock::now() - wallStart < std::chrono::milliseconds(200)) {
    }
    const uint64_t tickEnd = ticks();
    const auto wallEnd = clock::now();
    const double wallNs = std::chrono::duration<double, std::nano>(wallEnd - wallStart).count();
    c.nsPerTick = wallNs / static_cast<double>(tickEnd - tickStart);

    std::vector<uint64_t> deltas(200000);
    for (auto& d : deltas) {
        const uint64_t a = ticks();
        const uint64_t b = ticks();
        d = b - a;
    }
    std::nth_element(deltas.begin(), deltas.begin() + deltas.size() / 2, deltas.end());
    c.overheadTicks = static_cast<double>(deltas[deltas.size() / 2]);
    c.overheadNs = c.overheadTicks * c.nsPerTick;
    return c;
}

} // namespace lob::timing
