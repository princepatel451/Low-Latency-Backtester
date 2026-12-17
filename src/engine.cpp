#include "bt/engine.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace bt {
namespace {
constexpr Time kNever = std::numeric_limits<Time>::max();
int idx(Side s) { return static_cast<int>(s); }
std::uint64_t splitmix(std::uint64_t& s) {
    std::uint64_t z = (s += 0x9E3779B97F4A7C15ULL);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}
}  // namespace

Engine::Engine(const Config& cfg, Strategy& strategy, std::pmr::memory_resource* mem)
    : cfg_(cfg), strategy_(strategy), book_(mem), rng_(cfg.seed) {}

void Engine::on_event(const MarketEvent& e) {
    // Everything due strictly before this event runs against the book as it was.
    // Ties go to the market: our order loses the race.
    run_until(e.ts);
    now_ = e.ts;
    ++res_.events;
    const auto a = book_.apply(e);
    if (!a.ok) { ++res_.bad_events; return; }

    auto& used = consumed_[idx(a.side)];
    if (!used.empty()) {
        if (auto it = used.find(static_cast<std::uint64_t>(a.price)); it != used.end()) {
            // Fresh liquidity replenishes; removals cap what was consumed.
            if (e.type == EventType::Add) it->second -= a.qty;
            it->second = std::min(it->second, book_.level_qty(a.side, a.price));
            if (it->second <= 0) used.erase(it);
        }
    }
    match_resting(e, a);

    const Snapshot s = book_.snapshot(now_);
    if (s.valid()) last_mid_x2_ = s.bid + s.ask;
    sample(now_);
    data_.push_back({now_ + cfg_.md_latency, s});
}

void Engine::run_until(Time t) {
    for (;;) {
        const Time a = actions_.empty() ? kNever : actions_.front().at;
        const Time r = reports_.empty() ? kNever : reports_.front().at;
        const Time d = data_.empty() ? kNever : data_.front().at;
        const Time m = std::min({a, r, d});
        if (m >= t) return;
        now_ = m;
        if (a == m) {
            const Action x = actions_.front();
            actions_.pop_front();
            arrive(x);
        } else if (r == m) {
            const ExecReport x = reports_.front().r;
            reports_.pop_front();
            deliver(x);
        } else {
            seen_ = data_.front().s;
            data_.pop_front();
            strategy_.on_market(seen_, *this);
        }
    }
}

OrderId Engine::submit(Side side, OrderType type, Qty qty, Price limit) {
    const RiskLimits& risk = cfg_.risk;
    if (seen_.valid() && view_.equity(seen_.mid() * cfg_.tick_size) < -risk.max_loss) res_.halted = true;
    // Worst case: every pending order on this side fills.
    const Qty worst = sign(side) * view_.position + pending_[idx(side)] + qty;
    if (res_.halted || qty <= 0 || qty > risk.max_order_qty || worst > risk.max_position ||
        open_.size() >= risk.max_open_orders || (type != OrderType::Market && limit <= 0)) {
        ++res_.risk_rejects;
        return 0;
    }
    const OrderId id = next_id_++;
    const Time jitter = cfg_.latency_jitter > 0
        ? static_cast<Time>(splitmix(rng_) % static_cast<std::uint64_t>(cfg_.latency_jitter + 1)) : 0;
    last_arrival_ = std::max(last_arrival_, now_ + cfg_.order_latency + jitter);  // FIFO session
    actions_.push_back({last_arrival_, {id, qty, limit, seen_.valid() ? seen_.mid() : 0.0, 0, side, type}, false});
    open_.emplace(id, Open{qty, side, false});
    pending_[idx(side)] += qty;
    ++res_.orders;
    return id;
}

bool Engine::cancel(OrderId id) {
    const auto it = open_.find(id);
    if (it == open_.end() || it->second.cancel_sent) return false;
    it->second.cancel_sent = true;
    last_arrival_ = std::max(last_arrival_, now_ + cfg_.order_latency);
    Order o{};
    o.id = id;
    o.side = it->second.side;
    actions_.push_back({last_arrival_, o, true});
    ++res_.cancels;
    return true;
}

void Engine::arrive(const Action& a) {
    if (a.is_cancel) {
        auto& v = resting_[idx(a.order.side)];
        const auto it = std::find_if(v.begin(), v.end(), [&](const Order& o) { return o.id == a.order.id; });
        if (it == v.end()) return;  // too late: already filled
        report(*it, Status::Cancelled);
        v.erase(it);
        return;
    }
    Order o = a.order;
    take(o);
    if (o.leaves == 0) return;
    if (o.type == OrderType::Limit) {
        rest(o);
        report(o, Status::Accepted);
    } else {
        report(o, Status::Cancelled);  // Market / IOC remainder, or FOK kill
    }
}

double Engine::impact_now() const {
    if (cfg_.impact_decay <= 0) return 0.0;
    return impact_ * std::exp(-static_cast<double>(now_ - impact_ts_) / static_cast<double>(cfg_.impact_decay));
}

void Engine::take(Order& o) {
    const Side book_side = opposite(o.side);
    // Only adverse impact is applied; we never give ourselves a better price.
    const auto offset = static_cast<Price>(std::llround(std::max(0.0, sign(o.side) * impact_now())));
    auto& used = consumed_[idx(book_side)];
    struct Slice { Price level, px; Qty qty; };
    std::vector<Slice> plan;
    Qty need = o.leaves;
    book_.for_levels(book_side, [&](Price level, Qty total) {
        const Price px = level + sign(o.side) * offset;
        if (o.type != OrderType::Market && (o.side == Side::Buy ? px > o.limit : px < o.limit)) return false;
        const auto it = used.find(static_cast<std::uint64_t>(level));
        const Qty avail = total - (it == used.end() ? 0 : it->second);
        if (avail > 0) {
            const Qty q = std::min(avail, need);
            plan.push_back({level, px, q});
            need -= q;
        }
        return need > 0;
    });
    if (plan.empty() || (o.type == OrderType::FOK && need > 0)) return;

    Qty taken = 0;
    for (const Slice& s : plan) {
        used[static_cast<std::uint64_t>(s.level)] += s.qty;
        taken += s.qty;
        execute(o, s.px, s.qty, false);
    }
    impact_ = impact_now() + sign(o.side) * cfg_.impact_ticks_per_unit * static_cast<double>(taken);
    impact_ts_ = now_;
}

void Engine::rest(const Order& o) {
    Order r = o;
    r.queue_seq = book_.last_seq();
    auto& v = resting_[idx(r.side)];
    const auto pos = std::find_if(v.begin(), v.end(), [&](const Order& x) {
        return r.side == Side::Buy ? x.limit < r.limit : x.limit > r.limit;
    });
    v.insert(pos, r);
}

void Engine::match_resting(const MarketEvent& e, const OrderBook::Applied& a) {
    if (e.type == EventType::Reduce) return;  // cancels ahead are implicit in L3 sequencing
    // A trade hits our side directly; an add on the other side may cross us.
    const Side ours = e.type == EventType::Trade ? a.side : opposite(a.side);
    auto& v = resting_[idx(ours)];
    Qty avail = a.qty;
    for (auto it = v.begin(); it != v.end() && avail > 0;) {
        const bool through = ours == Side::Buy ? a.price < it->limit : a.price > it->limit;
        bool hit = through;
        if (a.price == it->limit)
            hit = e.type == EventType::Add || a.seq > it->queue_seq;  // we were ahead in the queue
        if (!hit) { ++it; continue; }
        const Qty q = std::min(avail, it->leaves);
        avail -= q;
        execute(*it, it->limit, q, true);
        if (it->leaves == 0) it = v.erase(it);
        else ++it;
    }
}

void Engine::execute(Order& o, Price px, Qty qty, bool maker) {
    const double price = static_cast<double>(px) * cfg_.tick_size;
    const double fee = price * static_cast<double>(qty) *
                       (maker ? cfg_.maker_fee_bps : cfg_.taker_fee_bps) * 1e-4;
    const double slip = o.decision_mid > 0
        ? sign(o.side) * (static_cast<double>(px) - o.decision_mid) * cfg_.tick_size * static_cast<double>(qty) : 0.0;
    o.leaves -= qty;
    true_.fill(o.side, qty, price, fee);
    res_.slippage += slip;
    res_.max_abs_position = std::max<Qty>(res_.max_abs_position, std::llabs(true_.position));
    res_.fills.push_back({now_, o.id, px, qty, fee, slip, o.side, maker});
    reports_.push_back({now_ + cfg_.report_latency,
                        {o.id, now_, px, qty, o.leaves, fee, o.side,
                         o.leaves ? Status::PartialFill : Status::Filled, maker}});
}

void Engine::report(const Order& o, Status st) {
    reports_.push_back({now_ + cfg_.report_latency, {o.id, now_, 0, 0, o.leaves, 0.0, o.side, st, false}});
}

void Engine::deliver(const ExecReport& r) {
    if (const auto it = open_.find(r.id); it != open_.end()) {
        if (r.is_fill()) {
            it->second.leaves -= r.qty;
            pending_[idx(r.side)] -= r.qty;
            view_.fill(r.side, r.qty, static_cast<double>(r.price) * cfg_.tick_size, r.fee);
        }
        if (r.terminal()) {
            pending_[idx(r.side)] -= it->second.leaves;
            open_.erase(it);
        }
    }
    strategy_.on_report(r, *this);
}

void Engine::sample(Time t) {
    const double eq = true_.equity(0.5 * static_cast<double>(last_mid_x2_) * cfg_.tick_size);
    peak_ = std::max(peak_, eq);
    res_.max_drawdown = std::max(res_.max_drawdown, peak_ - eq);
    if (t >= next_sample_) {
        res_.equity.push_back({t, eq, true_.position});
        next_sample_ = t + cfg_.equity_interval;
    }
}

Result Engine::finish() {
    const double mark = 0.5 * static_cast<double>(last_mid_x2_) * cfg_.tick_size;
    res_.pnl = true_.equity(mark);
    res_.realized = true_.realized;
    res_.unrealized = true_.unrealized(mark);
    res_.fees = true_.fees;
    res_.position = true_.position;
    res_.volume = true_.volume;
    res_.equity.push_back({now_, res_.pnl, true_.position});
    // Mean / stdev of sampled equity changes (per sample, deliberately not annualised).
    const auto n = res_.equity.size() - 1;
    if (n > 1) {
        double mean = 0, var = 0;
        for (std::size_t i = 1; i <= n; ++i) mean += res_.equity[i].equity - res_.equity[i - 1].equity;
        mean /= static_cast<double>(n);
        for (std::size_t i = 1; i <= n; ++i) {
            const double d = res_.equity[i].equity - res_.equity[i - 1].equity - mean;
            var += d * d;
        }
        var /= static_cast<double>(n - 1);
        if (var > 0) res_.sharpe = mean / std::sqrt(var);
    }
    return std::move(res_);
}

}  // namespace bt
