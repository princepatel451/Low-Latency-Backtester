#pragma once
#include <algorithm>
#include <cmath>
#include <memory>
#include <string>

#include "bt/engine.hpp"

namespace bt {

// Quotes both sides with passive limit orders; skews quotes against inventory.
class MarketMaker final : public Strategy {
public:
    explicit MarketMaker(Qty size = 10, double half_spread = 1.0, double skew = 0.02, Price tolerance = 1)
        : size_(size), half_(half_spread), skew_(skew), tol_(tolerance) {}
    void on_market(const Snapshot& s, Gateway& gw) override {
        if (!s.valid()) return;
        const double fair = s.mid() - skew_ * static_cast<double>(gw.position());
        quote(bid_, Side::Buy, std::min(static_cast<Price>(std::floor(fair - half_)), s.ask - 1), gw);
        quote(ask_, Side::Sell, std::max(static_cast<Price>(std::ceil(fair + half_)), s.bid + 1), gw);
    }
    void on_report(const ExecReport& r, Gateway&) override {
        if (!r.terminal()) return;
        if (r.id == bid_.id) bid_ = {};
        if (r.id == ask_.id) ask_ = {};
    }

private:
    struct Quote { OrderId id = 0; Price px = 0; };
    void quote(Quote& q, Side side, Price px, Gateway& gw) {
        if (!q.id) q = {gw.submit(side, OrderType::Limit, size_, px), px};
        // Small moves are tolerated: replacing loses our place in the queue.
        else if (std::llabs(q.px - px) > tol_) gw.cancel(q.id);  // re-quote once confirmed
    }
    Qty size_;
    double half_, skew_;
    Price tol_;
    Quote bid_, ask_;
};

// Base for taker strategies: at most one order in flight.
class OneShot : public Strategy {
public:
    void on_report(const ExecReport& r, Gateway&) override {
        if (r.terminal() && r.id == live_) live_ = 0;
    }

protected:
    void send(Gateway& gw, Side side, OrderType type, Qty qty, Price px = 0) {
        if (!live_ && qty > 0) live_ = gw.submit(side, type, qty, px);
    }
    OrderId live_ = 0;
};

// Fast/slow EMA crossover, aggressing with IOC orders.
class Momentum final : public OneShot {
public:
    explicit Momentum(Qty size = 20, double fast = 0.05, double slow = 0.005, double threshold = 1.0)
        : size_(size), fast_a_(fast), slow_a_(slow), th_(threshold) {}
    void on_market(const Snapshot& s, Gateway& gw) override {
        if (!s.valid()) return;
        if (n_++ == 0) fast_ = slow_ = s.mid();
        fast_ += fast_a_ * (s.mid() - fast_);
        slow_ += slow_a_ * (s.mid() - slow_);
        if (n_ < 500) return;
        const double sig = fast_ - slow_;
        const Qty pos = gw.position();
        if (sig > th_ && pos < size_) send(gw, Side::Buy, OrderType::IOC, size_ - pos, s.ask);
        else if (sig < -th_ && pos > -size_) send(gw, Side::Sell, OrderType::IOC, size_ + pos, s.bid);
    }

private:
    Qty size_;
    double fast_a_, slow_a_, th_, fast_ = 0, slow_ = 0;
    std::uint64_t n_ = 0;
};

// Exponentially weighted z-score: IOC to enter, market order to exit.
class MeanReversion final : public OneShot {
public:
    explicit MeanReversion(Qty size = 20, double alpha = 0.002, double entry = 2.0)
        : size_(size), alpha_(alpha), entry_(entry) {}
    void on_market(const Snapshot& s, Gateway& gw) override {
        if (!s.valid()) return;
        if (n_++ == 0) mean_ = s.mid();
        const double d = s.mid() - mean_;
        mean_ += alpha_ * d;
        var_ = (1 - alpha_) * (var_ + alpha_ * d * d);
        if (n_ < 1000 || var_ <= 0) return;
        const double z = (s.mid() - mean_) / std::sqrt(var_);
        const Qty pos = gw.position();
        if (pos == 0 && z > entry_) send(gw, Side::Sell, OrderType::IOC, size_, s.bid);
        else if (pos == 0 && z < -entry_) send(gw, Side::Buy, OrderType::IOC, size_, s.ask);
        else if ((pos > 0 && z >= 0) || (pos < 0 && z <= 0))
            send(gw, pos > 0 ? Side::Sell : Side::Buy, OrderType::Market, std::llabs(pos));
    }

private:
    Qty size_;
    double alpha_, entry_, mean_ = 0, var_ = 0;
    std::uint64_t n_ = 0;
};

// Trades with strong top-of-book imbalance using FOK; exits after a holding time.
class Imbalance final : public OneShot {
public:
    explicit Imbalance(Qty size = 10, double threshold = 0.8, Time hold = 2'000'000)
        : size_(size), th_(threshold), hold_(hold) {}
    void on_market(const Snapshot& s, Gateway& gw) override {
        if (!s.valid()) return;
        const Qty pos = gw.position();
        if (pos == 0) {
            if (s.imbalance() > th_) send(gw, Side::Buy, OrderType::FOK, size_, s.ask);
            else if (s.imbalance() < -th_) send(gw, Side::Sell, OrderType::FOK, size_, s.bid);
            entered_ = gw.now();
        } else if (gw.now() - entered_ >= hold_) {
            send(gw, pos > 0 ? Side::Sell : Side::Buy, OrderType::Market, std::llabs(pos));
        }
    }

private:
    Qty size_;
    double th_;
    Time hold_, entered_ = 0;
};

inline std::unique_ptr<Strategy> make_strategy(const std::string& name) {
    if (name == "maker") return std::make_unique<MarketMaker>();
    if (name == "momentum") return std::make_unique<Momentum>();
    if (name == "meanrev") return std::make_unique<MeanReversion>();
    if (name == "imbalance") return std::make_unique<Imbalance>();
    return nullptr;
}

}  // namespace bt
