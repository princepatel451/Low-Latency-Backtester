#pragma once
#include <cstdint>

namespace bt {

using Price = std::int64_t;    // integer ticks: no floating-point price keys
using Qty = std::int64_t;
using Time = std::int64_t;     // nanoseconds
using OrderId = std::uint64_t;

enum class Side : std::uint8_t { Buy, Sell };
enum class EventType : std::uint8_t { Add, Reduce, Trade };
enum class OrderType : std::uint8_t { Market, Limit, IOC, FOK };
enum class Status : std::uint8_t { Accepted, PartialFill, Filled, Cancelled, Rejected };

constexpr Side opposite(Side s) { return s == Side::Buy ? Side::Sell : Side::Buy; }
constexpr int sign(Side s) { return s == Side::Buy ? 1 : -1; }

// One L3 (order-by-order) market data message.
// `side` is always the side of the resting order, including for trades.
struct MarketEvent {
    Time ts;
    OrderId order_id;
    Price price;
    Qty qty;
    EventType type;
    Side side;
};

// Everything a strategy is allowed to know about the market. It is a copy
// taken at `ts` and delivered `md_latency` later.
struct Snapshot {
    Time ts = 0;
    Price bid = 0, ask = 0;            // valid only when the quantity is > 0
    Qty bid_qty = 0, ask_qty = 0;
    bool valid() const { return bid_qty > 0 && ask_qty > 0; }
    double mid() const { return 0.5 * static_cast<double>(bid + ask); }
    double imbalance() const {
        const auto total = bid_qty + ask_qty;
        return total ? static_cast<double>(bid_qty - ask_qty) / static_cast<double>(total) : 0.0;
    }
};

struct ExecReport {
    OrderId id = 0;
    Time exch_ts = 0;
    Price price = 0;       // fill price in ticks (0 for non-fills)
    Qty qty = 0;           // quantity filled by this report
    Qty leaves = 0;        // quantity still open (on Cancelled: quantity cancelled)
    double fee = 0.0;
    Side side = Side::Buy;
    Status status = Status::Accepted;
    bool maker = false;
    bool terminal() const {
        return status == Status::Filled || status == Status::Cancelled || status == Status::Rejected;
    }
    bool is_fill() const { return qty > 0 && (status == Status::Filled || status == Status::PartialFill); }
};

}  // namespace bt
