#include <sys/resource.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <new>

#include "bt/data.hpp"
#include "bt/runner.hpp"
#include "bt/strategies.hpp"

// Count every heap allocation in this binary.
static std::atomic<std::uint64_t> g_allocs{0};
void* operator new(std::size_t n) {
    g_allocs.fetch_add(1, std::memory_order_relaxed);
    if (void* p = std::malloc(n ? n : 1)) return p;
    throw std::bad_alloc{};
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }

void* operator new(std::size_t n, std::align_val_t a) {
    g_allocs.fetch_add(1, std::memory_order_relaxed);
    const auto al = static_cast<std::size_t>(a);
    if (void* p = std::aligned_alloc(al, (n + al - 1) / al * al)) return p;
    throw std::bad_alloc{};
}
void operator delete(void* p, std::align_val_t) noexcept { std::free(p); }
void operator delete(void* p, std::size_t, std::align_val_t) noexcept { std::free(p); }

using Clock = std::chrono::steady_clock;

// Best of `reps` to filter scheduler noise.
template <class F>
static double best_seconds(F&& f, int reps = 5) {
    double best = 1e30;
    for (int i = 0; i < reps; ++i) {
        const auto t0 = Clock::now();
        f();
        best = std::min(best, std::chrono::duration<double>(Clock::now() - t0).count());
    }
    return best;
}

int main(int argc, char** argv) {
    const std::size_t n = argc > 1 ? std::strtoull(argv[1], nullptr, 10) : 2'000'000;
    const auto data = bt::generate(n);
    const bt::Config cfg;
    const unsigned hw = std::max(1u, std::thread::hardware_concurrency());
    std::printf("events=%zu hardware_threads=%u\n\n", n, hw);

    std::puts("[memory] book reconstruction only");
    for (bool pooled : {false, true}) {
        std::uint64_t allocs = 0;
        std::size_t reserved = 0;
        const double s = best_seconds([&] {
            bt::PoolResource pool;
            bt::OrderBook book(pooled ? static_cast<std::pmr::memory_resource*>(&pool)
                                      : std::pmr::new_delete_resource());
            const auto before = g_allocs.load();
            for (const auto& e : data) book.apply(e);
            allocs = g_allocs.load() - before;
            reserved = pool.bytes_reserved();
        });
        std::printf("  %-5s %7.2f M events/s  heap allocations=%llu  pool=%zu KB\n", pooled ? "pool" : "heap",
                    static_cast<double>(n) / s / 1e6, static_cast<unsigned long long>(allocs), reserved / 1024);
    }

    std::puts("\n[throughput] full engine, single thread (pool vs heap)");
    for (bool pooled : {false, true}) {
        std::uint64_t allocs = 0;
        const double s = best_seconds([&] {
            bt::MarketMaker st;
            const auto before = g_allocs.load();
            bt::run(data.data(), n, st, cfg, pooled);
            allocs = g_allocs.load() - before;
        });
        std::printf("  maker (%-4s) %7.2f M events/s  heap allocations=%llu\n",
                    pooled ? "pool" : "heap", static_cast<double>(n) / s / 1e6,
                    static_cast<unsigned long long>(allocs));
    }
    for (const char* name : {"momentum", "meanrev", "imbalance"}) {
        const double s = best_seconds([&] {
            auto st = bt::make_strategy(name);
            bt::run(data.data(), n, *st, cfg);
        });
        std::printf("  %-12s %7.2f M events/s\n", name, static_cast<double>(n) / s / 1e6);
    }

    {
        bt::MarketMaker st;
        bt::PoolResource pool;
        bt::Engine engine(cfg, st, &pool);
        std::vector<std::uint32_t> ns(n);
        for (std::size_t i = 0; i < n; ++i) {
            const auto t0 = Clock::now();
            engine.on_event(data[i]);
            ns[i] = static_cast<std::uint32_t>(std::chrono::nanoseconds(Clock::now() - t0).count());
        }
        std::sort(ns.begin(), ns.end());
        std::printf("\n[latency] per event, maker (includes timer overhead)\n"
                    "  p50=%uns p95=%uns p99=%uns p99.9=%uns max=%uns\n",
                    ns[n / 2], ns[n * 95 / 100], ns[n * 99 / 100], ns[n * 999 / 1000], ns.back());
    }

    std::puts("\n[pipeline] CSV parse + simulate");
    bt::save_csv("bench.csv", data);
    for (bool piped : {false, true}) {
        const double s = best_seconds([&] {
            bt::MarketMaker st;
            bt::CsvReader reader("bench.csv");
            auto next = [&](bt::MarketEvent& e) { return reader.next(e); };
            piped ? bt::run_pipeline(next, st, cfg) : bt::run_stream(next, st, cfg);
        }, 3);
        std::printf("  %-15s %7.2f M events/s\n", piped ? "two threads" : "single thread",
                    static_cast<double>(n) / s / 1e6);
    }
    std::remove("bench.csv");

    auto cpu_seconds = [] {
        rusage u{};
        getrusage(RUSAGE_SELF, &u);
        return static_cast<double>(u.ru_utime.tv_sec + u.ru_stime.tv_sec) +
               static_cast<double>(u.ru_utime.tv_usec + u.ru_stime.tv_usec) * 1e-6;
    };

    std::puts("\n[sweep] 8 independent backtests");
    double base = 0;
    for (unsigned t : {1u, 2u, 4u, 8u}) {
        std::vector<std::unique_ptr<bt::Strategy>> owned;
        std::vector<bt::Strategy*> raw;
        for (int i = 0; i < 8; ++i) {
            owned.push_back(std::make_unique<bt::MarketMaker>(10, 0.5 + 0.5 * i));
            raw.push_back(owned.back().get());
        }
        const double c0 = cpu_seconds();
        const auto t0 = Clock::now();
        bt::run_parallel(data.data(), n, raw, cfg, t);
        const double wall = std::chrono::duration<double>(Clock::now() - t0).count();
        const double cpu = cpu_seconds() - c0;
        if (t == 1) base = wall;
        std::printf("  threads=%u %6.3fs speedup=%.2fx cpu=%.0f%%\n",
                    t, wall, base / wall, wall > 0 ? 100.0 * cpu / wall : 0.0);
    }

    rusage u{};
    getrusage(RUSAGE_SELF, &u);
#ifdef __APPLE__
    const double rss_mb = static_cast<double>(u.ru_maxrss) / (1024.0 * 1024.0);
#else
    const double rss_mb = static_cast<double>(u.ru_maxrss) / 1024.0;
#endif
    std::printf("\npeak RSS %.1f MB\n", rss_mb);
}
