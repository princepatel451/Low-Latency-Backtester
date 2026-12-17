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
    std::printf(failures ? "%d check(s) failed\n" : "all tests passed\n", failures);
    return failures != 0;
}
