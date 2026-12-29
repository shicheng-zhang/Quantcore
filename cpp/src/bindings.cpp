#include <pybind11/pybind11.h>
#include <pybind11/stl.h>
#include <pybind11/functional.h> // REQUIRED for std::function
#include "quantcore/event_bus.h"
#include "quantcore/data_engine.h"
#include "quantcore/feature_engine.h"
#include "quantcore/risk_engine.h"
#include <algorithm>
#include <cctype>
#include <string>

namespace py = pybind11;
using namespace quantcore;

namespace {
bool safe_query_sql(const std::string& sql) {
    std::string upper = sql;
    std::transform(upper.begin(), upper.end(), upper.begin(),
                   [](unsigned char c){ return std::toupper(c); });
    static const std::vector<std::string> allowed_prefixes = {
        "SELECT", "WITH", "SHOW", "DESCRIBE", "EXPLAIN"
    };
    for (const auto& prefix : allowed_prefixes) {
        if (upper.rfind(prefix, 0) == 0) return true;
    }
    return false;
}
} // namespace

PYBIND11_MODULE(quantcore_cpp, m) {
    m.doc() = "QuantCore C++ Engine";
    m.def("version", []() { return "1.2.1"; });
    m.def("thread_count", []() { return std::thread::hardware_concurrency(); });

    py::enum_<Side>(m, "Side").value("BUY", Side::BUY).value("SELL", Side::SELL);
    py::enum_<OrderType>(m, "OrderType").value("MARKET", OrderType::MARKET).value("LIMIT", OrderType::LIMIT);
    py::enum_<RiskDecision>(m, "RiskDecision").value("APPROVE", RiskDecision::APPROVE).value("REJECT", RiskDecision::REJECT).value("HALT_TRADING", RiskDecision::HALT_TRADING);

    py::class_<Position>(m, "Position")
        .def(py::init<>())
        .def_readwrite("symbol", &Position::symbol)
        .def_readwrite("quantity", &Position::quantity)
        .def_readwrite("average_cost", &Position::average_cost)
        .def_readwrite("unrealized_pnl", &Position::unrealized_pnl)
        .def_readwrite("entry_time_ns", &Position::entry_time_ns);

    py::class_<Tick>(m, "Tick").def(py::init<>()).def_readwrite("symbol", &Tick::symbol).def_readwrite("timestamp_ns", &Tick::timestamp_ns).def_readwrite("price", &Tick::price).def_readwrite("volume", &Tick::volume);
    py::class_<Order>(m, "Order")
        .def(py::init<>())
        .def_readwrite("id", &Order::id)
        .def_readwrite("symbol", &Order::symbol)
        .def_readwrite("side", &Order::side)
        .def_readwrite("type", &Order::type)
        .def_readwrite("quantity", &Order::quantity)
        .def_readwrite("limit_price", &Order::limit_price);
    py::class_<PortfolioSnapshot>(m, "PortfolioSnapshot")
        .def(py::init<>())
        .def_readwrite("timestamp_ns", &PortfolioSnapshot::timestamp_ns)
        .def_readwrite("total_equity", &PortfolioSnapshot::total_equity)
        .def_readwrite("daily_pnl", &PortfolioSnapshot::daily_pnl)
        .def_readwrite("cash", &PortfolioSnapshot::cash)
        .def_readwrite("drawdown_pct", &PortfolioSnapshot::drawdown_pct)
        // Positions drive every session-aware gate: flat deadline, concentration,
        // hold time. Without this the risk engine is not usable from Python.
        .def_readwrite("positions", &PortfolioSnapshot::positions);

    py::class_<EventBus>(m, "EventBus").def(py::init<>()).def("publish_tick", &EventBus::publish<Tick>);

    py::class_<DataEngine>(m, "DataEngine")
        .def(py::init<const std::string&>(), py::arg("db_path") = ":memory:")
        .def("load_parquet_directory", &DataEngine::load_parquet_directory)
        .def("query_sql", [](DataEngine& self, const std::string& sql) {
            if (!safe_query_sql(sql)) {
                throw std::invalid_argument("Unsafe SQL rejected: only SELECT/WITH/SHOW/DESCRIBE/EXPLAIN permitted");
            }
            auto result = self.connection().Query(sql);
            py::list rows;
            for (size_t i = 0; i < result->RowCount(); i++) {
                py::dict row;
                for (idx_t col = 0; col < result->ColumnCount(); col++)
                    row[result->ColumnName(col).c_str()] = result->GetValue(col, i).ToString();
                rows.append(row);
            }
            return rows;
        });

    py::class_<FeatureEngine>(m, "FeatureEngine")
        .def(py::init<>())
        .def_static("rolling_mean", &FeatureEngine::rolling_mean)
        .def_static("rolling_std", &FeatureEngine::rolling_std)
        .def_static("rolling_zscore", &FeatureEngine::rolling_zscore)
        .def_static("order_book_imbalance", &FeatureEngine::order_book_imbalance)
        .def_static("queue_imbalance", &FeatureEngine::queue_imbalance)
        .def_static("cumulative_delta", &FeatureEngine::cumulative_delta)
        .def_static("delta_imbalance", &FeatureEngine::delta_imbalance)
        .def_static("kyle_lambda", &FeatureEngine::kyle_lambda, py::arg("price_changes"), py::arg("signed_volumes"), py::arg("window")=20)
        .def_static("effective_spread_bps", &FeatureEngine::effective_spread_bps)
        .def_static("vpin", &FeatureEngine::vpin, py::arg("buy_volumes"), py::arg("sell_volumes"), py::arg("buckets")=50)
        .def_static("intraday_volume_profile", &FeatureEngine::intraday_volume_profile, py::arg("prices"), py::arg("volumes"), py::arg("bins")=24)
        .def_static("rvol", &FeatureEngine::rvol)
        .def_static("parkinson_volatility", &FeatureEngine::parkinson_volatility, py::arg("highs"), py::arg("lows"), py::arg("window")=20)
        .def_static("garman_klass_volatility", &FeatureEngine::garman_klass_volatility);

    py::class_<RiskConfig>(m, "RiskConfig")
        .def(py::init<>())
        .def_readwrite("max_position_pct", &RiskConfig::max_position_pct)
        .def_readwrite("max_daily_loss_pct", &RiskConfig::max_daily_loss_pct)
        .def_readwrite("max_drawdown_pct", &RiskConfig::max_drawdown_pct)
        .def_readwrite("max_intraday_loss_pct", &RiskConfig::max_intraday_loss_pct)
        .def_readwrite("max_trades_per_day", &RiskConfig::max_trades_per_day)
        .def_readwrite("max_consecutive_losses", &RiskConfig::max_consecutive_losses)
        .def_readwrite("max_position_hold_minutes", &RiskConfig::max_position_hold_minutes)
        // Session/day-trading fields (ns since midnight). Without these the
        // flat-deadline and session gates are permanently disabled from Python.
        .def_readwrite("session_start_ns", &RiskConfig::session_start_ns)
        .def_readwrite("session_end_ns", &RiskConfig::session_end_ns)
        .def_readwrite("flat_deadline_ns", &RiskConfig::flat_deadline_ns)
        .def_readwrite("tz_offset_minutes", &RiskConfig::tz_offset_minutes);
    py::class_<RiskResult>(m, "RiskResult").def_readonly("decision", &RiskResult::decision).def_readonly("reason", &RiskResult::reason);
    py::class_<RiskEngine>(m, "RiskEngine")
        .def(py::init<const RiskConfig&, EventBus&>())
        .def("check_order", &RiskEngine::check_order, py::arg("order"), py::arg("portfolio"), py::arg("reference_price") = 0.0)
        .def("update_portfolio", &RiskEngine::update_portfolio)
        .def("record_trade_result", &RiskEngine::record_trade_result)
        .def("record_order_filled", &RiskEngine::record_order_filled)
        .def("is_halted", &RiskEngine::is_halted)
        .def("reset_day", &RiskEngine::reset_day)
        .def("reset_halt", &RiskEngine::reset_halt)
        .def("trades_today", &RiskEngine::trades_today)
        .def("consecutive_losses", &RiskEngine::consecutive_losses);
}
