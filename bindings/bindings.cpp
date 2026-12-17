#include <pybind11/numpy.h>
#include <pybind11/pybind11.h>
#include <pybind11/stl.h>

#include "bt/data.hpp"
#include "bt/runner.hpp"
#include "bt/strategies.hpp"

namespace py = pybind11;
using namespace bt;
using Events = py::array_t<MarketEvent, py::array::c_style>;

namespace {
struct PyStrategy : Strategy {
    using Strategy::Strategy;
    void on_market(const Snapshot& s, Gateway& g) override {
        PYBIND11_OVERRIDE_PURE(void, Strategy, on_market, s, &g);  // pointer => no copy
    }
    void on_report(const ExecReport& r, Gateway& g) override {
        PYBIND11_OVERRIDE_IMPL(void, Strategy, "on_report", r, &g);
        Strategy::on_report(r, g);  // not overridden in Python
    }
};

template <class T>
py::array_t<T> to_numpy(const std::vector<T>& v) {
    return py::array_t<T>(static_cast<py::ssize_t>(v.size()), v.data());
}

void check_1d(const Events& e) {
    if (e.ndim() != 1) throw py::value_error("events must be one-dimensional");
    const auto* d = e.data();
    for (py::ssize_t i = 0; i < e.size(); ++i) {
        if (static_cast<unsigned>(d[i].type) > 2 || static_cast<unsigned>(d[i].side) > 1)
            throw py::value_error("invalid type or side code");
        if (i && d[i].ts < d[i - 1].ts) throw py::value_error("timestamps must be non-decreasing");
    }
}
}  // namespace

PYBIND11_MODULE(lle, m) {
    PYBIND11_NUMPY_DTYPE(MarketEvent, ts, order_id, price, qty, type, side);
    PYBIND11_NUMPY_DTYPE(Fill, ts, id, price, qty, fee, slippage, side, maker);
    PYBIND11_NUMPY_DTYPE(EquityPoint, ts, equity, position);
    m.attr("event_dtype") = py::dtype::of<MarketEvent>();

    py::enum_<Side>(m, "Side").value("Buy", Side::Buy).value("Sell", Side::Sell);
    py::enum_<OrderType>(m, "OrderType").value("Market", OrderType::Market).value("Limit", OrderType::Limit)
        .value("IOC", OrderType::IOC).value("FOK", OrderType::FOK);
    py::enum_<Status>(m, "Status").value("Accepted", Status::Accepted).value("PartialFill", Status::PartialFill)
        .value("Filled", Status::Filled).value("Cancelled", Status::Cancelled).value("Rejected", Status::Rejected);

    py::class_<Snapshot>(m, "Snapshot").def_readonly("ts", &Snapshot::ts).def_readonly("bid", &Snapshot::bid)
        .def_readonly("ask", &Snapshot::ask).def_readonly("bid_qty", &Snapshot::bid_qty)
        .def_readonly("ask_qty", &Snapshot::ask_qty).def_property_readonly("valid", &Snapshot::valid)
        .def_property_readonly("mid", &Snapshot::mid).def_property_readonly("imbalance", &Snapshot::imbalance);
    py::class_<ExecReport>(m, "ExecReport").def_readonly("id", &ExecReport::id)
        .def_readonly("price", &ExecReport::price).def_readonly("qty", &ExecReport::qty)
        .def_readonly("leaves", &ExecReport::leaves).def_readonly("side", &ExecReport::side)
        .def_readonly("status", &ExecReport::status).def_readonly("maker", &ExecReport::maker)
        .def_property_readonly("terminal", &ExecReport::terminal);

    py::class_<Gateway>(m, "Gateway")
        .def("submit", &Gateway::submit, py::arg("side"), py::arg("type"), py::arg("qty"), py::arg("limit") = 0)
        .def("cancel", &Gateway::cancel)
        .def_property_readonly("position", &Gateway::position)
        .def_property_readonly("now", &Gateway::now);

    py::class_<Strategy, PyStrategy>(m, "Strategy").def(py::init<>());
    py::class_<MarketMaker, Strategy>(m, "MarketMaker")
        .def(py::init<Qty, double, double, Price>(), py::arg("size") = 10, py::arg("half_spread") = 1.0,
             py::arg("skew") = 0.02, py::arg("tolerance") = 1);
    py::class_<Momentum, Strategy>(m, "Momentum")
        .def(py::init<Qty, double, double, double>(), py::arg("size") = 20, py::arg("fast") = 0.05,
             py::arg("slow") = 0.005, py::arg("threshold") = 1.0);
    py::class_<MeanReversion, Strategy>(m, "MeanReversion")
        .def(py::init<Qty, double, double>(), py::arg("size") = 20, py::arg("alpha") = 0.002,
             py::arg("entry") = 2.0);
    py::class_<Imbalance, Strategy>(m, "Imbalance")
        .def(py::init<Qty, double, Time>(), py::arg("size") = 10, py::arg("threshold") = 0.8,
             py::arg("hold") = 2'000'000);

    py::class_<RiskLimits>(m, "RiskLimits").def(py::init<>())
        .def_readwrite("max_order_qty", &RiskLimits::max_order_qty)
        .def_readwrite("max_position", &RiskLimits::max_position)
        .def_readwrite("max_open_orders", &RiskLimits::max_open_orders)
        .def_readwrite("max_loss", &RiskLimits::max_loss);
    py::class_<Config>(m, "Config").def(py::init<>())
        .def_readwrite("tick_size", &Config::tick_size).def_readwrite("md_latency", &Config::md_latency)
        .def_readwrite("order_latency", &Config::order_latency)
        .def_readwrite("report_latency", &Config::report_latency)
        .def_readwrite("latency_jitter", &Config::latency_jitter)
        .def_readwrite("taker_fee_bps", &Config::taker_fee_bps)
        .def_readwrite("maker_fee_bps", &Config::maker_fee_bps)
        .def_readwrite("impact_ticks_per_unit", &Config::impact_ticks_per_unit)
        .def_readwrite("impact_decay", &Config::impact_decay)
        .def_readwrite("equity_interval", &Config::equity_interval)
        .def_readwrite("seed", &Config::seed).def_readwrite("risk", &Config::risk);

    py::class_<Result>(m, "Result")
        .def_readonly("events", &Result::events).def_readonly("bad_events", &Result::bad_events)
        .def_readonly("orders", &Result::orders).def_readonly("cancels", &Result::cancels)
        .def_readonly("risk_rejects", &Result::risk_rejects).def_readonly("pnl", &Result::pnl)
        .def_readonly("realized", &Result::realized).def_readonly("unrealized", &Result::unrealized)
        .def_readonly("fees", &Result::fees).def_readonly("slippage", &Result::slippage)
        .def_readonly("max_drawdown", &Result::max_drawdown).def_readonly("sharpe", &Result::sharpe)
        .def_readonly("position", &Result::position).def_readonly("volume", &Result::volume)
        .def_readonly("halted", &Result::halted)
        .def_property_readonly("fills", [](const Result& r) { return to_numpy(r.fills); })
        .def_property_readonly("equity", [](const Result& r) { return to_numpy(r.equity); });

    m.def("generate", [](std::size_t n, std::uint64_t seed) { return to_numpy(generate(n, seed)); },
          py::arg("n"), py::arg("seed") = 1);
    m.def("load_csv", [](const std::string& p) { return to_numpy(load_csv(p)); });
    m.def("save_csv", [](const std::string& p, const Events& e) {
        check_1d(e);
        save_csv(p, {e.data(), e.data() + e.size()});
    });

    // The GIL is released while C++ runs; Python callbacks re-acquire it.
    m.def("run", [](const Events& e, Strategy& s, const Config& c) {
        check_1d(e);
        const auto* d = e.data();
        const auto n = static_cast<std::size_t>(e.size());
        py::gil_scoped_release release;
        return run(d, n, s, c);
    }, py::arg("events"), py::arg("strategy"), py::arg("config") = Config{});

    m.def("run_parallel", [](const Events& e, const std::vector<Strategy*>& s, const Config& c, unsigned threads) {
        check_1d(e);
        for (std::size_t i = 0; i < s.size(); ++i)
            for (std::size_t j = i + 1; j < s.size(); ++j)
                if (s[i] == s[j]) throw py::value_error("each job needs its own strategy instance");
        const auto* d = e.data();
        const auto n = static_cast<std::size_t>(e.size());
        py::gil_scoped_release release;
        return run_parallel(d, n, s, c, threads);
    }, py::arg("events"), py::arg("strategies"), py::arg("config") = Config{}, py::arg("threads") = 4);
}
