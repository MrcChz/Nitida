// Minimal parallel_for on std::thread: split [begin, end) into contiguous chunks.
#pragma once
#include <algorithm>
#include <thread>
#include <vector>

namespace nitida {

inline int numThreads() {
    unsigned n = std::thread::hardware_concurrency();
    return n == 0 ? 4 : (int)std::min(n, 16u);
}

// fn(i) is called for every i in [begin, end). Rows/tiles are independent.
template <typename Fn>
void parallelFor(int begin, int end, Fn fn) {
    int n = end - begin;
    if (n <= 0) return;
    int t = std::min(numThreads(), n);
    if (t <= 1) {
        for (int i = begin; i < end; ++i) fn(i);
        return;
    }
    std::vector<std::thread> pool;
    pool.reserve(t);
    // Interleaved assignment balances rows whose cost varies (e.g. image borders).
    for (int k = 0; k < t; ++k) {
        pool.emplace_back([=, &fn]() {
            for (int i = begin + k; i < end; i += t) fn(i);
        });
    }
    for (auto &th : pool) th.join();
}

}  // namespace nitida
