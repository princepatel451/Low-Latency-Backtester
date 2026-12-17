#pragma once
#include <atomic>
#include <cstddef>
#include <thread>
#include <vector>

namespace bt {

// Bounded lock-free single-producer / single-consumer ring.
template <class T>
class SpscRing {
public:
    explicit SpscRing(std::size_t capacity_pow2 = 1u << 14)
        : buf_(capacity_pow2), mask_(capacity_pow2 - 1) {}

    bool try_push(const T& v) {
        const auto t = tail_.load(std::memory_order_relaxed);
        if (t - head_cache_ == buf_.size()) {
            head_cache_ = head_.load(std::memory_order_acquire);
            if (t - head_cache_ == buf_.size()) return false;
        }
        buf_[t & mask_] = v;
        tail_.store(t + 1, std::memory_order_release);
        return true;
    }
    bool try_pop(T& v) {
        const auto h = head_.load(std::memory_order_relaxed);
        if (h == tail_cache_) {
            tail_cache_ = tail_.load(std::memory_order_acquire);
            if (h == tail_cache_) return false;
        }
        v = buf_[h & mask_];
        head_.store(h + 1, std::memory_order_release);
        return true;
    }

private:
    std::vector<T> buf_;
    std::size_t mask_;
    // Separate cache lines so producer and consumer don't false-share.
    alignas(64) std::atomic<std::size_t> head_{0};
    alignas(64) std::size_t tail_cache_ = 0;
    alignas(64) std::atomic<std::size_t> tail_{0};
    alignas(64) std::size_t head_cache_ = 0;
};

}  // namespace bt
