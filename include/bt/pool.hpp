#pragma once
#include <cstddef>
#include <memory>
#include <memory_resource>
#include <new>
#include <vector>

namespace bt {

// Size-classed free-list allocator for small, short-lived nodes (book orders,
// price levels, hash nodes). Not thread-safe by design: one pool per engine.
// Large or over-aligned requests go to the upstream heap.
class PoolResource final : public std::pmr::memory_resource {
public:
    PoolResource() = default;
    PoolResource(const PoolResource&) = delete;
    PoolResource& operator=(const PoolResource&) = delete;
    std::size_t bytes_reserved() const { return chunks_.size() * kChunk; }

private:
    static constexpr std::size_t kAlign = alignof(std::max_align_t);
    static constexpr std::size_t kMax = 256;
    static constexpr std::size_t kChunk = 64 * 1024;
    struct Free { Free* next; };

    static std::size_t class_of(std::size_t bytes) { return bytes ? (bytes - 1) / kAlign : 0; }

    void* do_allocate(std::size_t bytes, std::size_t align) override {
        if (bytes > kMax || align > kAlign)
            return std::pmr::new_delete_resource()->allocate(bytes, align);
        const auto c = class_of(bytes);
        if (Free* f = free_[c]) {
            free_[c] = f->next;
            return f;
        }
        const std::size_t size = (c + 1) * kAlign;
        if (left_ < size) {
            chunks_.push_back(std::make_unique<std::byte[]>(kChunk));
            cur_ = chunks_.back().get();
            left_ = kChunk;
        }
        void* p = cur_;
        cur_ += size;
        left_ -= size;
        return p;
    }

    void do_deallocate(void* p, std::size_t bytes, std::size_t align) override {
        if (bytes > kMax || align > kAlign) {
            std::pmr::new_delete_resource()->deallocate(p, bytes, align);
            return;
        }
        const auto c = class_of(bytes);
        free_[c] = ::new (p) Free{free_[c]};
    }

    bool do_is_equal(const std::pmr::memory_resource& o) const noexcept override { return this == &o; }

    Free* free_[kMax / kAlign] = {};
    std::vector<std::unique_ptr<std::byte[]>> chunks_;
    std::byte* cur_ = nullptr;
    std::size_t left_ = 0;
};

}  // namespace bt
