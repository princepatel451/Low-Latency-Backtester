#include "bt/data.hpp"

#include <algorithm>
#include <charconv>
#include <cstring>
#include <memory_resource>
#include <stdexcept>

#include "bt/order_book.hpp"
#include "bt/pool.hpp"

namespace bt {

std::vector<MarketEvent> generate(std::size_t n, std::uint64_t seed) {
    std::uint64_t state = seed;
    auto rnd = [&state](std::uint64_t bound) {
        std::uint64_t z = (state += 0x9E3779B97F4A7C15ULL);
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
        return (z ^ (z >> 31)) % bound;
    };

    PoolResource pool;
    OrderBook book(&pool);  // the generator keeps its own book so data stays consistent
    std::vector<MarketEvent> out;
    out.reserve(n);
    std::vector<OrderId> live;
    OrderId next_id = 1;
    Price fair = 10'000, drift = 0;
    Time ts = 0;

    while (out.size() < n) {
        ts += 1'000 + static_cast<Time>(rnd(20'000));
        if (rnd(2000) == 0) drift = static_cast<Price>(rnd(3)) - 1;  // short trending regimes
        if (rnd(40) == 0) fair += static_cast<Price>(rnd(3)) - 1 + (rnd(4) == 0 ? drift : 0);

        const auto roll = rnd(100);
        const bool thin = book.depth(Side::Buy) < 5 || book.depth(Side::Sell) < 5;
        MarketEvent e{};
        e.ts = ts;
        if (thin || (roll < 48 && live.size() < 3000)) {
            const Side side = rnd(2) ? Side::Buy : Side::Sell;
            const Price offset = 1 + static_cast<Price>(std::min(rnd(10), rnd(10)));
            Price px = fair - sign(side) * offset;
            if (const auto* opp = book.front(opposite(side)))  // passive adds never cross
                px = side == Side::Buy ? std::min(px, opp->price - 1) : std::max(px, opp->price + 1);
            e = {ts, next_id++, px, 1 + static_cast<Qty>(rnd(50)), EventType::Add, side};
            live.push_back(e.order_id);
        } else if (roll < 85) {
            if (live.empty()) continue;
            const auto i = rnd(live.size());
            const auto* o = book.find(live[i]);
            if (!o) {  // already filled: forget it lazily
                live[i] = live.back();
                live.pop_back();
                continue;
            }
            const Qty q = rnd(4) == 0 ? 1 + static_cast<Qty>(rnd(static_cast<std::uint64_t>(o->qty))) : o->qty;
            e = {ts, o->id, o->price, q, EventType::Reduce, o->side};
        } else {
            const auto* bid = book.front(Side::Buy);
            const auto* ask = book.front(Side::Sell);
            if (!bid || !ask) continue;
            // Takers push the market toward the latent fair value.
            const Price gap = 2 * fair - bid->price - ask->price;
            const bool buy_aggressor = rnd(100) < (gap > 0 ? 75u : gap < 0 ? 25u : 50u);
            const auto* o = buy_aggressor ? ask : bid;
            e = {ts, o->id, o->price, 1 + static_cast<Qty>(rnd(static_cast<std::uint64_t>(o->qty))),
                 EventType::Trade, o->side};
        }
        if (book.apply(e).ok) out.push_back(e);
    }
    return out;
}

void save_csv(const std::string& path, const std::vector<MarketEvent>& events) {
    std::FILE* f = std::fopen(path.c_str(), "w");
    if (!f) throw std::runtime_error("cannot write " + path);
    for (const auto& e : events)
        std::fprintf(f, "%lld,%c,%llu,%c,%lld,%lld\n", static_cast<long long>(e.ts),
                     "ART"[static_cast<int>(e.type)], static_cast<unsigned long long>(e.order_id),
                     e.side == Side::Buy ? 'B' : 'S', static_cast<long long>(e.price),
                     static_cast<long long>(e.qty));
    if (std::fclose(f) != 0) throw std::runtime_error("write failed: " + path);
}

CsvReader::CsvReader(const std::string& path) : file_(std::fopen(path.c_str(), "r")) {
    if (!file_) throw std::runtime_error("cannot open " + path);
}
CsvReader::~CsvReader() { std::fclose(file_); }

bool CsvReader::next(MarketEvent& e) {
    char buf[160];
    if (!std::fgets(buf, sizeof buf, file_)) return false;
    ++line_;
    const char* p = buf;
    const char* end = buf + std::strlen(buf);
    auto fail = [&] { throw std::runtime_error("bad CSV row " + std::to_string(line_)); };
    auto comma = [&] { if (p >= end || *p++ != ',') fail(); };
    auto num = [&](auto& v) {
        const auto [q, ec] = std::from_chars(p, end, v);
        if (ec != std::errc{}) fail();
        p = q;
    };
    auto chr = [&] { if (p >= end) fail(); return *p++; };

    num(e.ts); comma();
    const char t = chr(); comma();
    num(e.order_id); comma();
    const char s = chr(); comma();
    num(e.price); comma();
    num(e.qty);
    if ((t != 'A' && t != 'R' && t != 'T') || (s != 'B' && s != 'S') || e.ts < last_ts_) fail();
    e.type = t == 'A' ? EventType::Add : t == 'R' ? EventType::Reduce : EventType::Trade;
    e.side = s == 'B' ? Side::Buy : Side::Sell;
    last_ts_ = e.ts;
    return true;
}

std::vector<MarketEvent> load_csv(const std::string& path) {
    CsvReader r(path);
    std::vector<MarketEvent> out;
    for (MarketEvent e{}; r.next(e);) out.push_back(e);
    return out;
}

}  // namespace bt
