#pragma once
#include <atomic>
#include <exception>
#include <memory>
#include <thread>
#include <vector>

#include "bt/engine.hpp"
#include "bt/pool.hpp"
#include "bt/spsc.hpp"

namespace bt {

inline Result run(const MarketEvent* data, std::size_t n, Strategy& strategy, const Config& cfg,
                  bool pooled = true) {
    PoolResource pool;
    Engine engine(cfg, strategy,
                  pooled ? static_cast<std::pmr::memory_resource*>(&pool) : std::pmr::new_delete_resource());
    for (std::size_t i = 0; i < n; ++i) engine.on_event(data[i]);
    return engine.finish();
}

// Source is any callable `bool(MarketEvent&)`.
template <class Source>
Result run_stream(Source&& next, Strategy& strategy, const Config& cfg) {
    PoolResource pool;
    Engine engine(cfg, strategy, &pool);
    for (MarketEvent e{}; next(e);) engine.on_event(e);
    return engine.finish();
}

// Two-stage pipeline: the source (I/O, parsing) on one thread, the engine on the
// caller's thread. Event order is preserved, so results match run_stream exactly.
template <class Source>
Result run_pipeline(Source&& next, Strategy& strategy, const Config& cfg) {
    SpscRing<MarketEvent> ring;
    std::atomic<bool> done{false};
    std::exception_ptr error;
    std::jthread producer([&](std::stop_token stop) {
        try {
            for (MarketEvent e{}; !stop.stop_requested() && next(e);)
                while (!ring.try_push(e)) {
                    if (stop.stop_requested()) return;
                    std::this_thread::yield();
                }
        } catch (...) {
            error = std::current_exception();
        }
        done.store(true, std::memory_order_release);
    });

    // If the strategy throws, jthread's destructor requests stop and joins.
    PoolResource pool;
    Engine engine(cfg, strategy, &pool);
    MarketEvent e{};
    for (;;) {
        if (ring.try_pop(e)) engine.on_event(e);
        else if (done.load(std::memory_order_acquire)) {
            while (ring.try_pop(e)) engine.on_event(e);
            break;
        } else std::this_thread::yield();
    }
    producer.join();
    if (error) std::rethrow_exception(error);
    return engine.finish();
}

// Independent backtests (parameter sweeps, symbols) over shared read-only data.
// Each job has its own engine, pool and strategy: no locks on the hot path.
inline std::vector<Result> run_parallel(const MarketEvent* data, std::size_t n,
                                        const std::vector<Strategy*>& strategies, const Config& cfg,
                                        unsigned threads) {
    std::vector<Result> out(strategies.size());
    std::vector<std::exception_ptr> errors(strategies.size());
    std::atomic<std::size_t> next{0};
    auto worker = [&] {
        for (std::size_t i; (i = next.fetch_add(1)) < strategies.size();) {
            try {
                out[i] = run(data, n, *strategies[i], cfg);
            } catch (...) {
                errors[i] = std::current_exception();
            }
        }
    };
    {
        std::vector<std::jthread> pool;
        for (unsigned t = 1; t < threads; ++t) pool.emplace_back(worker);
        worker();
    }
    for (const auto& e : errors) if (e) std::rethrow_exception(e);
    return out;
}

}  // namespace bt
