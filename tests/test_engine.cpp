#include <cmath>
#include <cstdio>
#include <functional>
#include <vector>

#include "bt/data.hpp"
#include "bt/runner.hpp"
#include "bt/strategies.hpp"

using namespace bt;

static int failures = 0;
#define CHECK(x) \
    do { if (!(x)) { std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #x); ++failures; } } while (0)

// Runs a lambda on every snapshot and records reports.
struct Script : Strategy {
    std::function<void(const Snapshot&, Gateway&, int)> fn;
    std::vector<ExecReport> reports;
    int n = 0;
    void on_market(const Snapshot& s, Gateway& g) override { fn(s, g, n++); }
    void on_report(const ExecReport& r, Gateway&) override { reports.push_back(r); }
};

static Config zero_cost() {
    Config c;
    c.md_latency = c.order_latency = c.report_latency = c.latency_jitter = 0;
    c.taker_fee_bps = c.maker_fee_bps = c.impact_ticks_per_unit = 0;
    return c;
}
static MarketEvent add(Time t, OrderId id, Side s, Price p, Qty q) { return {t, id, p, q, EventType::Add, s}; }
static MarketEvent red(Time t, OrderId id, Qty q) { return {t, id, 0, q, EventType::Reduce, Side::Buy}; }
static MarketEvent trd(Time t, OrderId id, Qty q) { return {t, id, 0, q, EventType::Trade, Side::Buy}; }

// Book with 10 @ 99 bid, 5 @ 101 ask and 5 @ 102 ask; order sent on the third snapshot.
static Result one_order(OrderType type, Qty qty, Price limit, Config cfg = zero_cost()) {
    Script s;
    s.fn = [&](const Snapshot&, Gateway& g, int n) { if (n == 2) g.submit(Side::Buy, type, qty, limit); };
    const std::vector<MarketEvent> ev{add(10, 1, Side::Buy, 99, 10), add(20, 2, Side::Sell, 101, 5),
                                      add(30, 3, Side::Sell, 102, 5), add(1'000'000, 4, Side::Buy, 90, 1)};
    return run(ev.data(), ev.size(), s, cfg);
}

static void test_book() {
    PoolResource pool;
    OrderBook b(&pool);
    CHECK(b.apply(add(1, 1, Side::Buy, 100, 10)).ok);
    CHECK(b.apply(add(2, 2, Side::Buy, 100, 5)).ok);
    CHECK(!b.apply(add(3, 2, Side::Buy, 100, 5)).ok);  // duplicate id
    CHECK(b.apply(red(4, 1, 4)).ok);
    CHECK(b.level_qty(Side::Buy, 100) == 11);
    CHECK(b.front(Side::Buy)->id == 1);                // partial cancel keeps priority
    CHECK(b.apply(trd(5, 1, 100)).qty == 6);           // clamped
    CHECK(b.front(Side::Buy)->id == 2);
    CHECK(b.apply(red(6, 2, 5)).ok);
    CHECK(b.order_count() == 0 && b.depth(Side::Buy) == 0);
    CHECK(!b.apply(red(7, 2, 1)).ok);                  // unknown id
}

static void test_order_types() {
    CHECK(one_order(OrderType::Market, 8, 0).volume == 8);    // walks two levels
    CHECK(one_order(OrderType::IOC, 8, 101).volume == 5);     // price protected
    CHECK(one_order(OrderType::FOK, 8, 101).volume == 0);     // all or nothing
    CHECK(one_order(OrderType::FOK, 8, 102).volume == 8);
    CHECK(one_order(OrderType::Limit, 8, 101).volume == 5);   // remainder rests
    const auto m = one_order(OrderType::Market, 8, 0);
    CHECK(std::fabs(m.slippage - (5 * 0.01 + 3 * 0.02)) < 1e-9);  // vs mid 100
}

static void test_impact_and_consumption() {
    Config c = zero_cost();
    c.impact_ticks_per_unit = 1.0;
    c.impact_decay = 1'000'000'000;
    Script s;
    s.fn = [](const Snapshot&, Gateway& g, int n) {
        if (n == 1 || n == 2) g.submit(Side::Buy, OrderType::Market, 4);
    };
    const std::vector<MarketEvent> ev{add(10, 1, Side::Buy, 99, 10), add(20, 2, Side::Sell, 101, 5),
                                      add(30, 3, Side::Sell, 102, 5), add(40, 4, Side::Buy, 90, 1)};
    const auto r = run(ev.data(), ev.size(), s, c);
    CHECK(r.fills.size() == 3);
    if (r.fills.size() == 3) {
        CHECK(r.fills[0].price == 101 && r.fills[0].qty == 4);
        CHECK(r.fills[1].price == 105 && r.fills[1].qty == 1);  // 1 left at 101, plus 4 ticks impact
        CHECK(r.fills[2].price == 106 && r.fills[2].qty == 3);
    }
}

// Our bid at 100 joins behind 10 lots; returns our filled quantity.
static Qty queue_case(std::vector<MarketEvent> tail) {
    Script s;
    s.fn = [](const Snapshot&, Gateway& g, int n) { if (n == 1) g.submit(Side::Buy, OrderType::Limit, 5, 100); };
    std::vector<MarketEvent> ev{add(10, 1, Side::Buy, 100, 10), add(20, 2, Side::Sell, 105, 10),
                                add(30, 3, Side::Buy, 90, 1)};
    ev.insert(ev.end(), tail.begin(), tail.end());
    return run(ev.data(), ev.size(), s, zero_cost()).volume;
}

static void test_queue_position() {
    CHECK(queue_case({trd(40, 1, 10)}) == 0);                              // ahead of us
    CHECK(queue_case({add(40, 4, Side::Buy, 100, 8), trd(50, 4, 3)}) == 3);  // behind us
    CHECK(queue_case({add(40, 4, Side::Sell, 100, 2)}) == 2);              // marketable add
    CHECK(queue_case({add(40, 4, Side::Buy, 99, 8), trd(50, 4, 8)}) == 5);  // traded through
    CHECK(queue_case({red(40, 1, 10)}) == 0);                              // a cancel is not a fill
}

static void test_latency() {
    // The ask at 101 is cancelled 100 ns after the order is sent.
    auto go = [](Time latency) {
        Config c = zero_cost();
        c.order_latency = latency;
        Script s;
        s.fn = [](const Snapshot&, Gateway& g, int n) { if (n == 1) g.submit(Side::Buy, OrderType::IOC, 5, 101); };
        const std::vector<MarketEvent> ev{add(10, 1, Side::Buy, 99, 10), add(20, 2, Side::Sell, 101, 5),
                                          add(30, 3, Side::Buy, 90, 1), red(130, 2, 5),
                                          add(1000, 4, Side::Buy, 90, 1)};
        return run(ev.data(), ev.size(), s, c).volume;
    };
    CHECK(go(50) == 5);
    CHECK(go(200) == 0);
}

static void test_risk() {
    Config c = zero_cost();
    c.risk.max_position = 6;
    c.order_latency = 1'000'000;  // nothing fills before the second submit
    Script s;
    OrderId first = 0, second = 1;
    s.fn = [&](const Snapshot&, Gateway& g, int n) {
        if (n == 0) first = g.submit(Side::Buy, OrderType::Limit, 4, 100);
        if (n == 1) second = g.submit(Side::Buy, OrderType::Limit, 4, 100);
    };
    const std::vector<MarketEvent> ev{add(10, 1, Side::Buy, 99, 10), add(20, 2, Side::Sell, 101, 5),
                                      add(30, 3, Side::Buy, 90, 1)};
    const auto r = run(ev.data(), ev.size(), s, c);
    CHECK(first != 0 && second == 0 && r.risk_rejects == 1);
}

static void test_accounting() {
    Portfolio p;
    p.fill(Side::Buy, 10, 100, 1);
    p.fill(Side::Sell, 15, 110, 1);  // closes 10, opens short 5
    CHECK(p.position == -5 && p.realized == 100 && p.avg_price == 110);
    CHECK(std::fabs(p.equity(108) - (p.realized + p.unrealized(108) - p.fees)) < 1e-9);
}

static bool same_fills(const std::vector<Fill>& a, const std::vector<Fill>& b, std::size_t n) {
    if (a.size() < n || b.size() < n) return false;
    for (std::size_t i = 0; i < n; ++i)
        if (a[i].ts != b[i].ts || a[i].price != b[i].price || a[i].qty != b[i].qty || a[i].side != b[i].side)
            return false;
    return true;
}

static void test_strategies() {
    const auto data = generate(200'000, 7);
    const Config cfg;
    std::vector<Result> single;
    std::vector<std::unique_ptr<Strategy>> owned;
    std::vector<Strategy*> raw;
    for (const char* name : {"maker", "momentum", "meanrev", "imbalance"}) {
        auto a = make_strategy(name), b = make_strategy(name), c = make_strategy(name), d = make_strategy(name);
        const auto full = run(data.data(), data.size(), *a, cfg);
        CHECK(full.bad_events == 0 && !full.fills.empty());
        CHECK(std::fabs(full.pnl - (full.realized + full.unrealized - full.fees)) < 1e-6);
        CHECK(full.max_abs_position <= cfg.risk.max_position);

        // No look-ahead: cutting off the future must not change the past.
        const auto half = run(data.data(), data.size() / 2, *b, cfg);
        CHECK(same_fills(half.fills, full.fills, half.fills.size()));

        std::size_t i = 0;
        const auto piped = run_pipeline([&](MarketEvent& e) {
            if (i == data.size()) return false;
            e = data[i++];
            return true;
        }, *c, cfg);
        CHECK(piped.fills.size() == full.fills.size() && same_fills(piped.fills, full.fills, full.fills.size()));

        const auto heap = run(data.data(), data.size(), *d, cfg, false);
        CHECK(heap.pnl == full.pnl);

        single.push_back(full);
        owned.push_back(make_strategy(name));
        raw.push_back(owned.back().get());
    }
    const auto par = run_parallel(data.data(), data.size(), raw, cfg, 4);
    for (std::size_t i = 0; i < par.size(); ++i)
        CHECK(par[i].pnl == single[i].pnl && par[i].fills.size() == single[i].fills.size());
}

static void test_csv() {
    const auto a = generate(1000, 3);
    save_csv("roundtrip.csv", a);
    const auto b = load_csv("roundtrip.csv");
    CHECK(a.size() == b.size() && a.back().ts == b.back().ts && a.back().order_id == b.back().order_id);
    std::remove("roundtrip.csv");

    // Chronological check: CsvReader must reject backwards timestamps.
    {
        std::FILE* f = std::fopen("bad_ts.csv", "w");
        std::fputs("100,A,1,B,99,10\n50,A,2,S,101,10\n", f);
        std::fclose(f);
        bool threw = false;
        try {
            (void)load_csv("bad_ts.csv");
        } catch (const std::exception&) {
            threw = true;
        }
        std::remove("bad_ts.csv");
        CHECK(threw);
    }
}

static void test_buy_sell_and_partial_fills() {
    // Taker Sell matching against multiple bid levels, plus partial fill reports.
    {
        Script s;
        s.fn = [](const Snapshot&, Gateway& g, int n) {
            if (n == 2) g.submit(Side::Sell, OrderType::IOC, 8, 99);
        };
        const std::vector<MarketEvent> ev{
            add(10, 1, Side::Buy, 99, 5), add(20, 2, Side::Buy, 98, 5),
            add(30, 3, Side::Sell, 101, 5), add(100, 4, Side::Buy, 95, 1)};
        const auto r = run(ev.data(), ev.size(), s, zero_cost());
        CHECK(r.volume == 5 && r.fills.size() == 1);
        CHECK(r.fills[0].side == Side::Sell && r.fills[0].price == 99 && r.fills[0].qty == 5);
        bool saw_partial = false, saw_cancel = false;
        for (const auto& rep : s.reports) {
            if (rep.status == Status::PartialFill && rep.qty == 5 && rep.leaves == 3) saw_partial = true;
            if (rep.status == Status::Cancelled && rep.leaves == 3) saw_cancel = true;
        }
        CHECK(saw_partial && saw_cancel);
    }

    // Resting Sell Limit order partially filled across two trades.
    {
        Script s;
        s.fn = [](const Snapshot&, Gateway& g, int n) {
            if (n == 1) g.submit(Side::Sell, OrderType::Limit, 10, 101);
        };
        const std::vector<MarketEvent> ev{
            add(10, 1, Side::Buy, 99, 10), add(20, 2, Side::Sell, 101, 5),
            add(30, 3, Side::Sell, 101, 4), trd(40, 3, 4),
            add(50, 4, Side::Sell, 101, 6), trd(60, 4, 6),
            add(100, 5, Side::Buy, 99, 1)};
        const auto r = run(ev.data(), ev.size(), s, zero_cost());
        CHECK(r.volume == 10 && r.fills.size() == 2);
        CHECK(r.fills[0].qty == 4 && r.fills[1].qty == 6 && r.fills[0].maker && r.fills[1].maker);
        bool saw_partial = false, saw_filled = false;
        for (const auto& rep : s.reports) {
            if (rep.status == Status::PartialFill && rep.qty == 4 && rep.leaves == 6) saw_partial = true;
            if (rep.status == Status::Filled && rep.qty == 6 && rep.leaves == 0) saw_filled = true;
        }
        CHECK(saw_partial && saw_filled);
    }
}

static void test_fok_no_partial() {
    Script s;
    s.fn = [](const Snapshot&, Gateway& g, int n) {
        if (n == 2) g.submit(Side::Buy, OrderType::FOK, 10, 101);  // only 5 available at 101
    };
    const std::vector<MarketEvent> ev{
        add(10, 1, Side::Buy, 99, 10), add(20, 2, Side::Sell, 101, 5),
        add(30, 3, Side::Sell, 102, 10), add(100, 4, Side::Buy, 90, 1)};
    const auto r = run(ev.data(), ev.size(), s, zero_cost());
    CHECK(r.volume == 0 && r.fills.empty() && r.position == 0);
    CHECK(s.reports.size() == 1 && s.reports[0].status == Status::Cancelled && s.reports[0].leaves == 10);
}

static void test_order_cancellation() {
    // Cancel succeeds before a trade-through arrives.
    {
        Script s;
        OrderId oid = 0;
        s.fn = [&](const Snapshot&, Gateway& g, int n) {
            if (n == 1) oid = g.submit(Side::Buy, OrderType::Limit, 5, 100);
            if (n == 2) CHECK(g.cancel(oid));
        };
        const std::vector<MarketEvent> ev{
            add(10, 1, Side::Buy, 100, 10), add(20, 2, Side::Sell, 105, 10),
            add(30, 3, Side::Buy, 90, 1), add(40, 4, Side::Sell, 99, 10),
            add(100, 5, Side::Buy, 90, 1)};
        const auto r = run(ev.data(), ev.size(), s, zero_cost());
        CHECK(r.cancels == 1 && r.volume == 0 && r.fills.empty());
        bool saw_cancel = false;
        for (const auto& rep : s.reports)
            if (rep.id == oid && rep.status == Status::Cancelled) saw_cancel = true;
        CHECK(saw_cancel);
    }

    // Cancel arrives too late (order already filled).
    {
        Config c = zero_cost();
        c.order_latency = 50;
        Script s;
        OrderId oid = 0;
        s.fn = [&](const Snapshot&, Gateway& g, int n) {
            if (n == 1) oid = g.submit(Side::Buy, OrderType::Limit, 5, 100);
            if (n == 3) g.cancel(oid);  // sent at t=100, arrives at t=150 after fill at t=110
        };
        const std::vector<MarketEvent> ev{
            add(10, 1, Side::Buy, 100, 10), add(20, 2, Side::Sell, 105, 10),
            add(100, 3, Side::Buy, 90, 1), add(110, 4, Side::Sell, 100, 5),
            add(200, 5, Side::Buy, 90, 1)};
        const auto r = run(ev.data(), ev.size(), s, c);
        CHECK(r.volume == 5 && r.fills.size() == 1);
    }
}

static void test_fifo_sim_orders() {
    // Two simulated resting orders at the same price level must fill in FIFO order.
    Script s;
    OrderId o1 = 0, o2 = 0;
    s.fn = [&](const Snapshot&, Gateway& g, int n) {
        if (n == 1) o1 = g.submit(Side::Buy, OrderType::Limit, 5, 100);
        if (n == 2) o2 = g.submit(Side::Buy, OrderType::Limit, 5, 100);
    };
    const std::vector<MarketEvent> ev{
        add(10, 1, Side::Buy, 100, 10), add(20, 2, Side::Sell, 105, 10),
        add(30, 3, Side::Buy, 90, 1), add(40, 4, Side::Sell, 100, 5),
        add(100, 5, Side::Buy, 90, 1)};
    const auto r = run(ev.data(), ev.size(), s, zero_cost());
    CHECK(r.fills.size() == 1 && r.fills[0].id == o1 && r.fills[0].qty == 5);
    CHECK(o1 != 0 && o2 != 0 && o1 != o2);
}

static void test_latency_scheduling_and_ties() {
    // Market events win timestamp ties: order arriving at t=50 loses to cancel at t=50.
    {
        Config c = zero_cost();
        c.md_latency = 10;
        c.order_latency = 20;
        c.report_latency = 30;
        Script s;
        Qty pos_at_40 = -1, pos_at_90 = -1;
        s.fn = [&](const Snapshot& snap, Gateway& g, int) {
            if (snap.ts == 20) g.submit(Side::Buy, OrderType::IOC, 5, 101);  // sent at t=30, arrives t=50
            if (g.now() == 40) pos_at_40 = g.position();
            if (g.now() == 90) pos_at_90 = g.position();
        };
        const std::vector<MarketEvent> ev{
            add(10, 1, Side::Buy, 99, 10), add(20, 2, Side::Sell, 101, 5),
            add(30, 3, Side::Buy, 90, 1), red(50, 2, 5),
            add(80, 4, Side::Buy, 90, 1), add(200, 5, Side::Buy, 90, 1)};
        const auto r = run(ev.data(), ev.size(), s, c);
        CHECK(r.volume == 0 && pos_at_40 == 0 && pos_at_90 == 0);
    }

    // report_latency delays strategy's view of position after a fill.
    {
        Config c = zero_cost();
        c.md_latency = 10;
        c.order_latency = 20;
        c.report_latency = 30;
        Script s;
        Qty pos_at_60 = -1, pos_at_90 = -1;
        s.fn = [&](const Snapshot& snap, Gateway& g, int) {
            if (snap.ts == 20) g.submit(Side::Buy, OrderType::IOC, 5, 101);  // fills at t=50, report at t=80
            if (g.now() == 60) pos_at_60 = g.position();
            if (g.now() == 90) pos_at_90 = g.position();
        };
        const std::vector<MarketEvent> ev{
            add(10, 1, Side::Buy, 99, 10), add(20, 2, Side::Sell, 101, 5),
            add(50, 3, Side::Buy, 90, 1), add(80, 4, Side::Buy, 90, 1),
            add(200, 5, Side::Buy, 90, 1)};
        const auto r = run(ev.data(), ev.size(), s, c);
        CHECK(r.volume == 5 && pos_at_60 == 0 && pos_at_90 == 5);
    }
}

int main() {
    test_book();
    test_order_types();
    test_impact_and_consumption();
    test_queue_position();
    test_latency();
    test_risk();
    test_accounting();
    test_strategies();
    test_csv();
    test_buy_sell_and_partial_fills();
    test_fok_no_partial();
    test_order_cancellation();
    test_fifo_sim_orders();
    test_latency_scheduling_and_ties();
    std::printf(failures ? "%d check(s) failed\n" : "all tests passed\n", failures);
    return failures != 0;
}
