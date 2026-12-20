#pragma once
// One small pool for the scans' independent reads: up to 4 threads, each
// pulling the next index itself, the calling thread included.
#include <algorithm>
#include <atomic>
#include <functional>
#include <thread>

namespace minisys {

inline void ParallelFor(size_t count, const std::function<void(size_t)>& work) {
    if (count == 0) return;
    size_t threads = std::min<size_t>(4, count);
    threads = std::min<size_t>(threads, std::max<size_t>(1, std::thread::hardware_concurrency()));
    std::atomic<size_t> next(0);
    const auto pull = [&] {
        for (;;) {
            const size_t k = next.fetch_add(1);
            if (k >= count) return;
            work(k);
        }
    };
    std::vector<std::thread> pool;
    pool.reserve(threads - 1);
    for (size_t i = 1; i < threads; ++i) pool.emplace_back(pull);
    pull();
    for (auto& t : pool) t.join();
}

} // namespace minisys
