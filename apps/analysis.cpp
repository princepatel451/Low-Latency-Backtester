#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "bt/data.hpp"
#include "bt/runner.hpp"
#include "bt/strategies.hpp"

namespace {

void print_header() {
    std::printf("%-10s %7s %7s %8s %10s %9s %9s %9s %8s %6s\n",
                "strategy", "orders", "fills", "volume", "pnl", "fees", "slippage", "max_dd", "sharpe", "maxpos");
}

void print_row(const char* name, const bt::Result& r) {
    std::printf("%-10s %7llu %7zu %8lld %10.2f %9.2f %9.2f %9.2f %8.4f %6lld\n",
                name,
                static_cast<unsigned long long>(r.orders),
                r.fills.size(),
                static_cast<long long>(r.volume),
                r.pnl,
                r.fees,
                r.slippage,
                r.max_drawdown,
                r.sharpe,
                static_cast<long long>(r.max_abs_position));
}

std::vector<bt::MarketEvent> scale_liquidity(const std::vector<bt::MarketEvent>& src, double factor) {
    std::vector<bt::MarketEvent> out = src;
    for (auto& e : out) {
        e.qty = std::max<bt::Qty>(1, static_cast<bt::Qty>(static_cast<double>(e.qty) * factor));
    }
    return out;
}

}  // namespace

int main(int argc, char** argv) try {
    std::size_t n = 1'000'000;
    std::string csv;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--events" && i + 1 < argc) n = std::stoull(argv[++i]);
        else if (a == "--data" && i + 1 < argc) csv = argv[++i];
    }

    const auto data = csv.empty() ? bt::generate(n, 42) : bt::load_csv(csv);
    std::printf("Dataset: %s (%zu events)\n\n", csv.empty() ? "synthetic(seed=42)" : csv.c_str(), data.size());

    // B. Strategy Comparison (identical execution assumptions)
    std::puts("=== B. Strategy Comparison (Default Execution Config) ===");
    print_header();
    const bt::Config base_cfg;
    for (const char* name : {"momentum", "meanrev", "imbalance"}) {
        auto st = bt::make_strategy(name);
        const auto r = bt::run(data.data(), data.size(), *st, base_cfg);
        print_row(name, r);
    }

    // C. Execution Cost Analysis
    std::puts("\n=== C. Execution Cost Analysis ===");
    struct Scenario {
        const char* label;
        bt::Config cfg;
        const std::vector<bt::MarketEvent>* ev;
    };

    bt::Config zero_cfg;
    zero_cfg.md_latency = 0;
    zero_cfg.order_latency = 0;
    zero_cfg.report_latency = 0;
    zero_cfg.latency_jitter = 0;
    zero_cfg.taker_fee_bps = 0.0;
    zero_cfg.maker_fee_bps = 0.0;
    zero_cfg.impact_ticks_per_unit = 0.0;

    bt::Config real_cfg;  // default realistic fees, impact, and latency

    bt::Config fixed_low_lat;
    fixed_low_lat.order_latency = 50'000;
    fixed_low_lat.latency_jitter = 0;

    bt::Config fixed_high_lat;
    fixed_high_lat.order_latency = 500'000;
    fixed_high_lat.latency_jitter = 0;

    bt::Config var_lat;
    var_lat.order_latency = 50'000;
    var_lat.latency_jitter = 200'000;

    const auto thin_data = scale_liquidity(data, 0.25);
    const auto deep_data = scale_liquidity(data, 4.0);

    const std::vector<Scenario> scenarios{
        {"1. Zero Tx Costs & Zero Latency", zero_cfg, &data},
        {"2. Realistic Tx Costs & Impact", real_cfg, &data},
        {"3a. Fixed Latency (50 us, 0 jitter)", fixed_low_lat, &data},
        {"3b. Fixed Latency (500 us, 0 jitter)", fixed_high_lat, &data},
        {"4. Variable Latency (50 us + 200 us jitter)", var_lat, &data},
        {"5a. Thin Liquidity (0.25x book qty)", real_cfg, &thin_data},
        {"5b. Normal Liquidity (1.0x book qty)", real_cfg, &data},
        {"5c. Deep Liquidity (4.0x book qty)", real_cfg, &deep_data},
    };

    for (const auto& sc : scenarios) {
        std::printf("\n[%s]\n", sc.label);
        print_header();
        for (const char* name : {"maker", "momentum", "meanrev", "imbalance"}) {
            auto st = bt::make_strategy(name);
            const auto r = bt::run(sc.ev->data(), sc.ev->size(), *st, sc.cfg);
            print_row(name, r);
        }
    }
    return 0;
} catch (const std::exception& e) {
    std::fprintf(stderr, "error: %s\n", e.what());
    return 1;
}
