#pragma once
#include <algorithm>
#include <functional>
#include <map>
#include <memory_resource>
#include <new>
#include <unordered_map>

#include "bt/types.hpp"

namespace bt {

// L3 limit order book rebuilt from Add / Reduce / Trade messages.
// Each resting order carries an arrival sequence number, which gives exact
// queue priority relative to the simulator's own orders.
class OrderBook {
public:
    struct Order {
        OrderId id;
        Price price;
        Qty qty;
        std::uint64_t seq;
        Order* prev;
        Order* next;
        Side side;
    };
    struct Level {
        Qty total = 0;
        Order* head = nullptr;
        Order* tail = nullptr;
    };
    struct Applied {
        bool ok = false;
        Price price = 0;
        Qty qty = 0;
        std::uint64_t seq = 0;  // sequence of the affected resting order
        Side side = Side::Buy;
    };

    explicit OrderBook(std::pmr::memory_resource* mem = std::pmr::get_default_resource())
        : mem_(mem), bids_(mem), asks_(mem), orders_(mem) {}
    OrderBook(const OrderBook&) = delete;
    OrderBook& operator=(const OrderBook&) = delete;
    ~OrderBook() {
        for (auto& [id, o] : orders_) mem_->deallocate(o, sizeof(Order), alignof(Order));
    }

    // Unknown ids, duplicate adds and non-positive quantities are rejected.
    Applied apply(const MarketEvent& e) {
        if (e.qty <= 0) return {};
        if (e.type == EventType::Add) {
            auto [it, inserted] = orders_.try_emplace(e.order_id, nullptr);
            if (!inserted) return {};
            Level& lv = e.side == Side::Buy ? bids_[e.price] : asks_[e.price];
            void* raw = mem_->allocate(sizeof(Order), alignof(Order));
            auto* o = ::new (raw) Order{e.order_id, e.price, e.qty, ++seq_, lv.tail, nullptr, e.side};
            (lv.tail ? lv.tail->next : lv.head) = o;
            lv.tail = o;
            lv.total += e.qty;
            it->second = o;
            return {true, e.price, e.qty, o->seq, e.side};
        }
        const auto it = orders_.find(e.order_id);
        if (it == orders_.end()) return {};
        Order* o = it->second;
        const Applied res{true, o->price, std::min(e.qty, o->qty), o->seq, o->side};
        if (o->side == Side::Buy) reduce(bids_, o, res.qty);
        else reduce(asks_, o, res.qty);
        if (o->qty == 0) {
            orders_.erase(it);
            mem_->deallocate(o, sizeof(Order), alignof(Order));
        }
        return res;
    }

    // Visit levels on one side from best to worst until f returns false.
    template <class F>
    void for_levels(Side side, F&& f) const {
        if (side == Side::Buy) {
            for (const auto& [p, lv] : bids_) if (!f(p, lv.total)) return;
        } else {
            for (const auto& [p, lv] : asks_) if (!f(p, lv.total)) return;
        }
    }

    Qty level_qty(Side side, Price p) const {
        if (side == Side::Buy) {
            const auto it = bids_.find(p);
            return it == bids_.end() ? 0 : it->second.total;
        }
        const auto it = asks_.find(p);
        return it == asks_.end() ? 0 : it->second.total;
    }

    // Oldest order at the best price, or nullptr.
    const Order* front(Side side) const {
        if (side == Side::Buy) return bids_.empty() ? nullptr : bids_.begin()->second.head;
        return asks_.empty() ? nullptr : asks_.begin()->second.head;
    }
    const Order* find(OrderId id) const {
        const auto it = orders_.find(id);
        return it == orders_.end() ? nullptr : it->second;
    }

    Snapshot snapshot(Time ts) const {
        Snapshot s;
        s.ts = ts;
        if (!bids_.empty()) { s.bid = bids_.begin()->first; s.bid_qty = bids_.begin()->second.total; }
        if (!asks_.empty()) { s.ask = asks_.begin()->first; s.ask_qty = asks_.begin()->second.total; }
        return s;
    }

    std::uint64_t last_seq() const { return seq_; }
    std::size_t order_count() const { return orders_.size(); }
    std::size_t depth(Side s) const { return s == Side::Buy ? bids_.size() : asks_.size(); }

private:
    template <class Map>
    void reduce(Map& side, Order* o, Qty q) {
        const auto it = side.find(o->price);
        Level& lv = it->second;
        o->qty -= q;
        lv.total -= q;
        if (o->qty > 0) return;  // partial reduction keeps queue priority
        (o->prev ? o->prev->next : lv.head) = o->next;
        (o->next ? o->next->prev : lv.tail) = o->prev;
        if (!lv.head) side.erase(it);
    }

    std::pmr::memory_resource* mem_;
    std::pmr::map<Price, Level, std::greater<>> bids_;
    std::pmr::map<Price, Level> asks_;
    std::pmr::unordered_map<OrderId, Order*> orders_;
    std::uint64_t seq_ = 0;
};

}  // namespace bt
