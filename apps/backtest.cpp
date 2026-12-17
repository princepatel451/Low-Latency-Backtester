#include <cstdio>
#include <cstdlib>
#include <string>

#include "bt/data.hpp"
#include "bt/runner.hpp"
#include "bt/strategies.hpp"

int main(int argc, char** argv) try {
    std::string name = "all", csv, out;
    std::size_t n = 1'000'000;
    bool pipeline = false;
    bt::Config cfg;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        const bool has = i + 1 < argc;
        if (a == "--strategy" && has) name = argv[++i];
        else if (a == "--data" && has) csv = argv[++i];
        else if (a == "--events" && has) n = std::stoull(argv[++i]);
        else if (a == "--latency-us" && has) cfg.order_latency = std::stoll(argv[++i]) * 1000;
        else if (a == "--save" && has) out = argv[++i];
        else if (a == "--pipeline") pipeline = true;
        else {
            std::puts("usage: backtest [--strategy maker|momentum|meanrev|imbalance|all] [--events N]\n"
                      "                [--data file.csv] [--latency-us N] [--save file.csv] [--pipeline]");
            return a == "--help" ? 0 : 2;
        }
    }
    const auto data = csv.empty() ? bt::generate(n) : bt::load_csv(csv);
    if (!out.empty()) bt::save_csv(out, data);

    std::printf("%-10s %8s %8s %10s %9s %9s %9s %6s %7s\n", "strategy", "orders", "fills", "pnl",
                "fees", "slippage", "max_dd", "pos", "maxpos");
    for (const char* s : {"maker", "momentum", "meanrev", "imbalance"}) {
        if (name != "all" && name != s) continue;
        auto strategy = bt::make_strategy(s);
        bt::Result r;
        if (pipeline) {
            std::size_t i = 0;
            r = bt::run_pipeline([&](bt::MarketEvent& e) {
                if (i == data.size()) return false;
                e = data[i++];
                return true;
            }, *strategy, cfg);
        } else {
            r = bt::run(data.data(), data.size(), *strategy, cfg);
        }
        std::printf("%-10s %8llu %8zu %10.2f %9.2f %9.2f %9.2f %6lld %7lld\n", s,
                    static_cast<unsigned long long>(r.orders), r.fills.size(), r.pnl, r.fees, r.slippage,
                    r.max_drawdown, static_cast<long long>(r.position),
                    static_cast<long long>(r.max_abs_position));
    }
} catch (const std::exception& e) {
    std::fprintf(stderr, "error: %s\n", e.what());
    return 1;
}
