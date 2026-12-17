#include <algorithm>
#include <cmath>
#include <limits>

#include "engine/Mixer.hpp"

namespace sonoryta::detail {

void CallbackHistogram::record(u64 ns, u64 periodNs, u32 frameCount) noexcept {
    const u64 us = ns / 1000;
    const usize bucket = us < kBuckets ? static_cast<usize>(us) : kBuckets;
    buckets[bucket].fetch_add(1, std::memory_order_relaxed);
    count.fetch_add(1, std::memory_order_relaxed);
    totalNs.fetch_add(ns, std::memory_order_relaxed);
    frames.fetch_add(frameCount, std::memory_order_relaxed);
    u64 prevMin = minNs.load(std::memory_order_relaxed);
    while (ns < prevMin && !minNs.compare_exchange_weak(prevMin, ns, std::memory_order_relaxed)) {
    }
    u64 prev = maxNs.load(std::memory_order_relaxed);
    while (ns > prev && !maxNs.compare_exchange_weak(prev, ns, std::memory_order_relaxed)) {
    }
    if (periodNs != 0 && ns > periodNs) {
        overruns.fetch_add(1, std::memory_order_relaxed);
    }
}

void CallbackHistogram::reset() noexcept {
    for (usize i = 0; i <= kBuckets; ++i) {
        buckets[i].store(0, std::memory_order_relaxed);
    }
    count.store(0, std::memory_order_relaxed);
    totalNs.store(0, std::memory_order_relaxed);
    minNs.store(std::numeric_limits<u64>::max(), std::memory_order_relaxed);
    maxNs.store(0, std::memory_order_relaxed);
    overruns.store(0, std::memory_order_relaxed);
    frames.store(0, std::memory_order_relaxed);
}

f64 CallbackHistogram::minUs() const noexcept {
    const u64 v = minNs.load(std::memory_order_relaxed);
    return v == std::numeric_limits<u64>::max() ? 0.0 : static_cast<f64>(v) / 1000.0;
}

f64 CallbackHistogram::percentileUs(f64 p) const noexcept {
    u64 total = 0;
    for (usize i = 0; i <= kBuckets; ++i) {
        total += buckets[i].load(std::memory_order_relaxed);
    }
    if (total == 0) {
        return 0.0;
    }
    const u64 rank = static_cast<u64>(std::ceil(std::clamp(p, 0.0, 1.0) * static_cast<f64>(total)));
    u64 seen = 0;
    for (usize i = 0; i <= kBuckets; ++i) {
        seen += buckets[i].load(std::memory_order_relaxed);
        if (seen >= std::max<u64>(rank, 1)) {
            // 칸의 위쪽 끝 (보수적) — 넘침 칸은 최댓값
            return i < kBuckets ? static_cast<f64>(i + 1) : static_cast<f64>(maxNs.load()) / 1000.0;
        }
    }
    return static_cast<f64>(maxNs.load()) / 1000.0;
}

} // namespace sonoryta::detail
