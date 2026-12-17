#pragma once
#include <deque>
#include <memory_resource>
#include <unordered_map>
#include <vector>

#include "bt/order_book.hpp"
#include "bt/portfolio.hpp"
#include "bt/types.hpp"

namespace bt {

struct RiskLimits {
    Qty max_order_qty = 100;
    Qty max_position = 500;
    std::size_t max_open_orders = 16;
    double max_loss = 1e12;  // kill switch: stop new orders beyond this loss
};

struct Config {
    double tick_size = 0.01;
    Time md_latency = 20'000;      // exchange -> strategy
    Time order_latency = 50'000;   // strategy -> exchange (orders and cancels)
    Time report_latency = 20'000;  // exchange -> strategy (acks and fills)
    Time latency_jitter = 10'000;  // uniform extra delay on the order path
    double taker_fee_bps = 0.3;
    double maker_fee_bps = -0.1;   // negative = rebate
    double impact_ticks_per_unit = 0.002;
    Time impact_decay = 50'000'000;  // e-folding time of impact
    Time equity_interval = 100'000'000;
    std::uint64_t seed = 42;
    RiskLimits risk;
};

// What a strategy can do. Position and open orders reflect only the execution
// reports that have already arrived.
class Gateway {
public:
    virtual ~Gateway() = default;
    virtual OrderId submit(Side side, OrderType type, Qty qty, Price limit = 0) = 0;  // 0 = risk reject
    virtual bool cancel(OrderId id) = 0;
    virtual Qty position() const = 0;
    virtual Time now() const = 0;
};

class Strategy {
public:
    virtual ~Strategy() = default;
    virtual void on_market(const Snapshot& s, Gateway& gw) = 0;
    virtual void on_report(const ExecReport&, Gateway&) {}
};

struct Fill {
    Time ts;
    OrderId id;
    Price price;
    Qty qty;
    double fee;
    double slippage;  // vs. the mid the strategy saw when it sent the order
    Side side;
    bool maker;
};

struct EquityPoint { Time ts; double equity; Qty position; };

struct Result {
    std::uint64_t events = 0, bad_events = 0, orders = 0, cancels = 0, risk_rejects = 0;
    double pnl = 0, realized = 0, unrealized = 0, fees = 0, slippage = 0;
    double max_drawdown = 0, sharpe = 0;
    Qty position = 0, volume = 0, max_abs_position = 0;
    bool halted = false;
    std::vector<Fill> fills;
    std::vector<EquityPoint> equity;
};

class Engine final : public Gateway {
public:
    Engine(const Config& cfg, Strategy& strategy,
           std::pmr::memory_resource* mem = std::pmr::get_default_resource());

    void on_event(const MarketEvent& e);  // events must be in timestamp order
    Result finish();                      // call once; orders still in flight are dropped

    OrderId submit(Side side, OrderType type, Qty qty, Price limit = 0) override;
    bool cancel(OrderId id) override;
    Qty position() const override { return view_.position; }
    Time now() const override { return now_; }
    const OrderBook& book() const { return book_; }

private:
    struct Order {
        OrderId id;
        Qty leaves;
        Price limit;
        double decision_mid;
        std::uint64_t queue_seq;  // book orders with seq <= this are ahead of us
        Side side;
        OrderType type;
    };
    struct Action { Time at; Order order; bool is_cancel; };
    struct Report { Time at; ExecReport r; };
    struct Data { Time at; Snapshot s; };
    struct Open { Qty leaves; Side side; bool cancel_sent; };

    void run_until(Time t);
    void arrive(const Action& a);
    void take(Order& o);
    void rest(const Order& o);
    void match_resting(const MarketEvent& e, const OrderBook::Applied& a);
    void execute(Order& o, Price px, Qty qty, bool maker);
    void report(const Order& o, Status st);
    void deliver(const ExecReport& r);
    void sample(Time t);
    double impact_now() const;

    Config cfg_;
    Strategy& strategy_;
    OrderBook book_;
    Time now_ = 0, last_arrival_ = 0, next_sample_ = 0, impact_ts_ = 0;
    OrderId next_id_ = 1;
    std::uint64_t rng_;
    double impact_ = 0.0;  // signed, in ticks

    // Each queue has non-decreasing delivery times, so FIFOs replace a heap.
    std::deque<Action> actions_;
    std::deque<Report> reports_;
    std::deque<Data> data_;

    std::vector<Order> resting_[2];  // our passive orders, in price-time priority
    std::unordered_map<std::uint64_t, Qty> consumed_[2];  // liquidity we already took
    std::unordered_map<OrderId, Open> open_;              // strategy-side view
    Qty pending_[2] = {0, 0};

    Portfolio true_, view_;  // exchange truth vs. what reports have told us
    Snapshot seen_;          // last snapshot delivered to the strategy
    Price last_mid_x2_ = 0;
    double peak_ = 0.0;
    Result res_;
};

}  // namespace bt
