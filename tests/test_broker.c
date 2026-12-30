/* Tests for Phase 5: unified slippage, paper broker (risk gate + ledger +
 * loss-streak wiring), execution algorithms, and CIO metrics. */
#include "quantcore/broker.h"
#include "quantcore/cio.h"
#include "quantcore/exec_algos.h"
#include "quantcore/slippage.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int g_checks = 0;
static int g_failures = 0;

#define CHECK(cond)                                                                \
    do {                                                                           \
        ++g_checks;                                                                \
        if (!(cond)) {                                                             \
            fprintf(stderr, "FAILED: %s\n  at %s:%d\n", #cond, __FILE__, __LINE__); \
            ++g_failures;                                                          \
        }                                                                          \
    } while (0)

#define CHECK_NEAR(a, b, tol)                                                      \
    do {                                                                           \
        ++g_checks;                                                                \
        const double _a = (double)(a);                                             \
        const double _b = (double)(b);                                             \
        if (!(fabs(_a - _b) <= (tol))) {                                           \
            fprintf(stderr, "FAILED: |%.12g - %.12g| > %g\n  at %s:%d\n", _a, _b,  \
                    (double)(tol), __FILE__, __LINE__);                            \
            ++g_failures;                                                          \
        }                                                                          \
    } while (0)

static double round2(double x) { return rint(x * 100.0) / 100.0; }

static void test_slippage(void) {
    qc_slippage_model_t eq, crypto;
    qc_slippage_default_model(&eq, 0);
    qc_slippage_default_model(&crypto, 1);
    CHECK_NEAR(eq.eta, 0.15, 1e-12);
    CHECK_NEAR(eq.sigma, 0.02, 1e-12);
    CHECK_NEAR(eq.adv, 50000.0, 1e-12);
    CHECK_NEAR(crypto.adv, 1000000.0, 1e-12);

    const double base = 0.15 * 0.02 * sqrt(1000.0 / 50000.0) * 10000.0;
    CHECK_NEAR(qc_slippage_base_bps(1000.0, 0.02, 50000.0, 0.15), base, 1e-12);
    CHECK_NEAR(qc_slippage_base_bps(0.0, 0.02, 50000.0, 0.15), 0.0, 1e-12);
    CHECK_NEAR(qc_slippage_algo_bps("MARKET", 1000.0, &eq), fmax(1.0, base * 3.0), 1e-12);
    CHECK_NEAR(qc_slippage_algo_bps("VWAP", 1000.0, &eq), fmax(0.5, base * 0.43), 1e-12);
    CHECK_NEAR(qc_slippage_algo_bps("TWAP", 1000.0, &eq), fmax(0.8, base * 1.2), 1e-12);
    CHECK_NEAR(qc_slippage_commission("VWAP", 1000.0), 5.0, 1e-12);
    CHECK_NEAR(qc_slippage_commission("MARKET", 1000.0), 0.0, 1e-12);
    CHECK_NEAR(qc_slippage_commission("TWAP", 1000.0), 0.0, 1e-12);

    /* Clamps. */
    CHECK_NEAR(qc_slippage_algo_bps("MARKET", 1.0, &eq), 1.0, 1e-12);
    CHECK_NEAR(qc_slippage_algo_bps("VWAP", 1.0, &eq), 0.5, 1e-12);
    CHECK_NEAR(qc_slippage_algo_bps("TWAP", 1.0, &eq), 0.8, 1e-12);
    CHECK_NEAR(qc_slippage_algo_bps("MARKET", 1e12, &eq), 50.0, 1e-12);
    CHECK_NEAR(qc_slippage_algo_bps("TWAP", 1e12, &eq), 50.0, 1e-12);

    /* Crypto ADV reduces impact. */
    const double cbase = 0.15 * 0.02 * sqrt(1000.0 / 1000000.0) * 10000.0;
    CHECK_NEAR(qc_slippage_algo_bps("MARKET", 1000.0, &crypto), fmax(1.0, cbase * 3.0), 1e-12);
    CHECK_NEAR(qc_slippage_algo_bps("VWAP", 1000.0, &crypto), 0.5, 1e-12);

    CHECK_NEAR(qc_slippage_fill_price(100.0, 1, 12.727922061357855),
               100.0 * (1.0 + 12.727922061357855 / 10000.0), 1e-12);
    CHECK_NEAR(qc_slippage_fill_price(100.0, 0, 12.727922061357855),
               100.0 * (1.0 - 12.727922061357855 / 10000.0), 1e-12);
}

static void fresh_broker(qc_paper_broker_t *b) {
    CHECK(qc_broker_init(b, ":memory:", "data", 0) == 0);
}

static void test_broker(void) {
    qc_paper_broker_t b;
    qc_order_result_t r;
    fresh_broker(&b);

    /* Validation. */
    CHECK(qc_broker_submit_order(&b, "AAPL", "HOLD", 10, "MARKET", 1, 100.0, 0, &r) == 0);
    CHECK(strcmp(r.status, "REJECTED") == 0 && strcmp(r.reason, "INVALID_ORDER") == 0);
    CHECK(qc_broker_submit_order(&b, "AAPL", "BUY", 10, "LIMIT", 1, 100.0, 0, &r) == 0);
    CHECK(strcmp(r.reason, "INVALID_ORDER") == 0);
    CHECK(qc_broker_submit_order(&b, "AAPL", "BUY", 0, "MARKET", 1, 100.0, 0, &r) == 0);
    CHECK(strcmp(r.reason, "INVALID_QUANTITY") == 0);
    CHECK(qc_broker_submit_order(&b, "AAPL", "BUY", NAN, "MARKET", 1, 100.0, 0, &r) == 0);
    CHECK(strcmp(r.reason, "INVALID_QUANTITY") == 0);
    CHECK(qc_broker_submit_order(&b, "AAPL", "BUY", 10, "MARKET", 1, -1.0, 0, &r) == 0);
    CHECK(strcmp(r.reason, "INVALID_PRICE") == 0);
    CHECK(qc_broker_submit_order(&b, "ZZZZ", "BUY", 10, "MARKET", 0, 0.0, 0, &r) == 0);
    CHECK(strcmp(r.status, "REJECTED") == 0);
    CHECK(strcmp(r.reason, "NO_MARKET_PRICE") == 0);
    CHECK(strstr(r.detail, "ZZZZ") != NULL);
    qc_broker_destroy(&b);

    /* Local CSV cache mark price. */
    fresh_broker(&b);
    CHECK_NEAR(qc_broker_local_mark_price(&b, "spy"), 735.53998, 1e-4);
    CHECK(isnan(qc_broker_local_mark_price(&b, "ZZZZ")));
    CHECK(qc_broker_submit_order(&b, "spy", "BUY", 10, "MARKET", 0, 0.0, 0, &r) == 0);
    CHECK(strcmp(r.status, "FILLED") == 0);
    CHECK(strstr(r.price_source, "local_cache") != NULL);
    CHECK_NEAR(r.theoretical_price, 735.54, 1e-9);
    const double spy_slip = fmax(1.0, 0.15 * 0.02 * sqrt(10.0 / 50000.0) * 10000.0 * 3.0);
    CHECK_NEAR(r.slippage_bps, spy_slip, 1e-12);
    const double spy_fill = 735.53998 * (1.0 + spy_slip / 10000.0);
    CHECK_NEAR(r.fill_price, round2(spy_fill), 1e-9);
    qc_ledger_state_t state;
    CHECK(qc_ledger_get_state(&b.ledger, &state) == 0);
    CHECK_NEAR(state.cash, 1000000.0 - 10.0 * spy_fill, 1e-4);
    CHECK(state.n_positions == 1 && strcmp(state.positions[0].symbol, "SPY") == 0);
    CHECK_NEAR(state.positions[0].qty, 10.0, 1e-12);
    qc_broker_destroy(&b);

    /* Simulated mark, full round trip, risk trade counting. */
    fresh_broker(&b);
    CHECK(qc_broker_submit_order(&b, "aapl", "BUY", 100, "market", 0, 0.0, 1, &r) == 0);
    CHECK(strcmp(r.status, "FILLED") == 0);
    CHECK(strcmp(r.symbol, "AAPL") == 0);
    CHECK(strcmp(r.side, "BUY") == 0);
    CHECK(strcmp(r.price_source, "simulated") == 0);
    CHECK(strcmp(r.risk_check, "passed") == 0);
    CHECK_NEAR(r.theoretical_price, 225.5, 1e-9);
    const double aapl_slip = fmax(1.0, 0.15 * 0.02 * sqrt(100.0 / 50000.0) * 10000.0 * 3.0);
    CHECK_NEAR(r.slippage_bps, aapl_slip, 1e-12);
    const double aapl_fill = 225.5 * (1.0 + aapl_slip / 10000.0);
    CHECK_NEAR(r.fill_price, round2(aapl_fill), 1e-9);
    CHECK_NEAR(r.commission, 0.0, 1e-12);
    CHECK(qc_ledger_get_state(&b.ledger, &state) == 0);
    CHECK(state.n_positions == 1);
    CHECK_NEAR(state.positions[0].qty, 100.0, 1e-12);
    CHECK_NEAR(state.positions[0].avg_cost, aapl_fill, 1e-9);
    CHECK(qc_risk_engine_trades_today(&b.risk) == 1);
    CHECK(qc_risk_engine_consecutive_losses(&b.risk) == 0);

    /* Sell at a profit: realized P&L is a win, streak stays zero. */
    CHECK(qc_broker_submit_order(&b, "AAPL", "SELL", 100, "MARKET", 1, 230.0, 0, &r) == 0);
    CHECK(strcmp(r.status, "FILLED") == 0);
    CHECK(strcmp(r.price_source, "caller_price") == 0);
    CHECK_NEAR(r.theoretical_price, 230.0, 1e-9);
    CHECK(qc_risk_engine_trades_today(&b.risk) == 2);
    CHECK(qc_risk_engine_consecutive_losses(&b.risk) == 0);
    CHECK(qc_ledger_get_state(&b.ledger, &state) == 0);
    CHECK(state.n_positions == 0);
    CHECK(state.cash > 1000000.0);

    /* Insufficient position. */
    CHECK(qc_broker_submit_order(&b, "SPY", "SELL", 1, "MARKET", 1, 100.0, 0, &r) == 0);
    CHECK(strcmp(r.status, "REJECTED") == 0 && strcmp(r.reason, "INSUFFICIENT_POSITION") == 0);
    qc_broker_destroy(&b);

    /* Risk gate concentration limit (default max_position_pct = 5%). */
    fresh_broker(&b);
    CHECK(qc_broker_submit_order(&b, "SPY", "BUY", 1000, "MARKET", 1, 100.0, 0, &r) == 0);
    CHECK(strcmp(r.status, "REJECTED") == 0 && strcmp(r.reason, "RISK_REJECT") == 0);
    CHECK(strcmp(r.risk_check, "rejected") == 0);
    CHECK(strstr(r.detail, "exceeds limit") != NULL);
    CHECK(qc_ledger_trade_count(&b.ledger) == 0);
    qc_broker_destroy(&b);

    /* Insufficient buying power (risk limits relaxed). */
    fresh_broker(&b);
    b.risk.config.max_position_pct = 1000.0;
    b.risk.config.max_trades_per_day = 1000;
    CHECK(qc_broker_submit_order(&b, "AAPL", "BUY", 20000, "MARKET", 1, 100.0, 0, &r) == 0);
    CHECK(strcmp(r.status, "REJECTED") == 0);
    CHECK(strcmp(r.reason, "INSUFFICIENT_BUYING_POWER") == 0);
    qc_broker_destroy(&b);

    /* VWAP commission and slippage via the unified model. */
    fresh_broker(&b);
    b.risk.config.max_position_pct = 1.0;
    CHECK(qc_broker_submit_order(&b, "AAPL", "BUY", 1000, "VWAP", 0, 0.0, 1, &r) == 0);
    CHECK(strcmp(r.status, "FILLED") == 0);
    const double vbase = 0.15 * 0.02 * sqrt(1000.0 / 50000.0) * 10000.0;
    const double vslip = fmax(0.5, vbase * 0.43);
    CHECK_NEAR(r.slippage_bps, vslip, 1e-12);
    CHECK_NEAR(r.commission, 5.0, 1e-9);
    const double vfill = 225.5 * (1.0 + vslip / 10000.0);
    CHECK_NEAR(r.fill_price, round2(vfill), 1e-9);
    CHECK(qc_ledger_get_state(&b.ledger, &state) == 0);
    CHECK_NEAR(state.cash, 1000000.0 - 1000.0 * vfill - 5.0, 1e-2);
    qc_broker_destroy(&b);

    /* Loss-streak fix: two losing round trips halt the risk engine. */
    fresh_broker(&b);
    b.risk.config.max_position_pct = 1.0;
    b.risk.config.max_consecutive_losses = 2;
    CHECK(!qc_risk_engine_is_halted(&b.risk));
    for (int i = 0; i < 2; ++i) {
        CHECK(qc_broker_submit_order(&b, "AAPL", "BUY", 100, "MARKET", 0, 0.0, 1, &r) == 0);
        CHECK(strcmp(r.status, "FILLED") == 0);
        CHECK(qc_broker_submit_order(&b, "AAPL", "SELL", 100, "MARKET", 1, 200.0, 0, &r) == 0);
        CHECK(strcmp(r.status, "FILLED") == 0);
        if (i == 0) {
            CHECK(qc_risk_engine_consecutive_losses(&b.risk) == 1);
            CHECK(!qc_risk_engine_is_halted(&b.risk));
        }
    }
    CHECK(qc_risk_engine_consecutive_losses(&b.risk) == 2);
    CHECK(qc_risk_engine_is_halted(&b.risk));
    CHECK(qc_risk_engine_trades_today(&b.risk) == 4);
    CHECK(qc_broker_submit_order(&b, "AAPL", "BUY", 100, "MARKET", 0, 0.0, 1, &r) == 0);
    CHECK(strcmp(r.status, "REJECTED") == 0);
    CHECK(strstr(r.detail, "halted") != NULL);
    qc_broker_destroy(&b);

    /* Windowed-loss close resets the streak when a later trade wins. */
    fresh_broker(&b);
    b.risk.config.max_position_pct = 1.0;
    b.risk.config.max_consecutive_losses = 3;
    CHECK(qc_broker_submit_order(&b, "AAPL", "BUY", 100, "MARKET", 0, 0.0, 1, &r) == 0);
    CHECK(qc_broker_submit_order(&b, "AAPL", "SELL", 100, "MARKET", 1, 200.0, 0, &r) == 0);
    CHECK(qc_risk_engine_consecutive_losses(&b.risk) == 1);
    CHECK(qc_broker_submit_order(&b, "AAPL", "BUY", 100, "MARKET", 0, 0.0, 1, &r) == 0);
    CHECK(qc_broker_submit_order(&b, "AAPL", "SELL", 100, "MARKET", 1, 300.0, 0, &r) == 0);
    CHECK(qc_risk_engine_consecutive_losses(&b.risk) == 0);
    qc_broker_destroy(&b);
}

static void test_exec_algos(void) {
    double prices[40], volumes[40];
    for (int i = 0; i < 40; ++i) {
        prices[i] = 100.0 + 0.2 * (double)i + sin((double)i * 0.5);
        volumes[i] = 1000.0 + 200.0 * (double)(i % 5) + 50.0 * (double)i;
    }
    qc_exec_result_t r;
    CHECK(qc_exec_simulate("AAPL", 1000, "MARKET", prices, volumes, 40, &r) == 0);
    CHECK(strcmp(r.symbol, "AAPL") == 0);
    CHECK(strcmp(r.algo, "MARKET") == 0);
    CHECK(r.target_shares == 1000 && r.executed_shares == 1000);
    CHECK_NEAR(r.benchmark_vwap, 104.48556636874952, 1e-9);
    CHECK_NEAR(r.avg_execution_price, 108.51490184653352, 1e-8);
    CHECK_NEAR(r.slippage_bps, 385.64, 1e-9);
    CHECK_NEAR(r.market_slippage_bps, 385.64, 1e-9);
    CHECK_NEAR(r.savings_vs_market, 0.0, 1e-9);

    CHECK(qc_exec_simulate("AAPL", 1000, "TWAP", prices, volumes, 40, &r) == 0);
    CHECK(r.executed_shares == 1000);
    CHECK_NEAR(r.benchmark_vwap, 104.48556636874952, 1e-9);
    CHECK_NEAR(r.avg_execution_price, 103.58657274077326, 1e-8);
    CHECK_NEAR(r.slippage_bps, -86.04, 1e-9);
    CHECK_NEAR(r.market_slippage_bps, 385.64, 1e-9);
    CHECK_NEAR(r.savings_vs_market, 4928.33, 1e-9);

    CHECK(qc_exec_simulate("AAPL", 1000, "VWAP", prices, volumes, 40, &r) == 0);
    CHECK(r.executed_shares == 1000);
    CHECK_NEAR(r.avg_execution_price, 104.59937020810807, 1e-8);
    CHECK_NEAR(r.slippage_bps, 10.89, 1e-9);
    CHECK_NEAR(r.market_slippage_bps, 385.64, 1e-9);
    CHECK_NEAR(r.savings_vs_market, 3915.53, 1e-9);

    CHECK(qc_exec_simulate("AAPL", 1, "VWAP", prices, volumes, 40, &r) == 0);
    CHECK(r.executed_shares == 1);
    CHECK_NEAR(r.avg_execution_price, 107.75526470352344, 1e-8);
    CHECK_NEAR(r.slippage_bps, 312.93, 1e-9);
    CHECK_NEAR(r.market_slippage_bps, 376.21, 1e-9);
    CHECK_NEAR(r.savings_vs_market, 0.66, 1e-9);

    /* Guards. */
    CHECK(qc_exec_simulate("AAPL", 100, "MARKET", prices, volumes, 0, &r) == -1);
    CHECK(qc_exec_simulate("AAPL", 100, "LIMIT", prices, volumes, 40, &r) == -1);
    CHECK(qc_exec_simulate("AAPL", -1, "MARKET", prices, volumes, 40, &r) == -1);
    double zero_vols[40] = {0};
    CHECK(qc_exec_simulate("AAPL", 100, "MARKET", prices, zero_vols, 40, &r) == -1);
    CHECK(qc_exec_simulate(NULL, 100, "MARKET", prices, volumes, 40, &r) == -1);
}

static void test_cio(void) {
    mkdir("build/engine_tmp", 0755);
    const char *veto_path = "build/engine_tmp/veto_count.json";
    unlink(veto_path);
    CHECK(qc_veto_read(veto_path) == 0);
    CHECK(qc_veto_increment(veto_path) == 1);
    CHECK(qc_veto_increment(veto_path) == 2);
    CHECK(qc_veto_read(veto_path) == 2);
    qc_veto_write(veto_path, 7);
    CHECK(qc_veto_read(veto_path) == 7);

    qc_paper_ledger_t ledger;
    CHECK(qc_ledger_open(&ledger, ":memory:") == 0);
    qc_cio_metrics_t m;
    /* Empty ledger: flat equity, zero P&L, no trades, no slippage. */
    CHECK(qc_cio_metrics(&ledger, veto_path, &m) == 0);
    CHECK(m.has_total_equity == 1);
    CHECK_NEAR(m.total_equity, 1000000.0, 1e-9);
    CHECK_NEAR(m.total_pnl, 0.0, 1e-9);
    CHECK(m.trades_executed == 0);
    CHECK(m.has_avg_slippage == 0);
    CHECK(m.vetoes_triggered == 7);
    CHECK(strlen(m.error) == 0);

    CHECK(qc_ledger_execute_fill(&ledger, "SPY", "BUY", 10, 400.0, 1.0, 0.5, NULL) == 0);
    CHECK(qc_cio_metrics(&ledger, veto_path, &m) == 0);
    CHECK_NEAR(m.total_equity, 999999.5, 1e-9);
    CHECK_NEAR(m.total_pnl, -0.5, 1e-9);
    CHECK(m.trades_executed == 1);
    CHECK(m.has_avg_slippage == 1);
    CHECK_NEAR(m.avg_slippage_bps, 1.0, 1e-9);

    CHECK(qc_ledger_execute_fill(&ledger, "SPY", "SELL", 5, 410.0, 3.0, 0.0, NULL) == 0);
    CHECK(qc_cio_metrics(&ledger, veto_path, &m) == 0);
    CHECK_NEAR(m.total_equity, 1000049.5, 1e-9);
    CHECK_NEAR(m.total_pnl, 49.5, 1e-9);
    CHECK(m.trades_executed == 2);
    CHECK_NEAR(m.avg_slippage_bps, 2.0, 1e-9);
    CHECK(m.vetoes_triggered == 7);
    qc_ledger_close(&ledger);

    /* No broker: unavailable fields are absent, error explains why. */
    CHECK(qc_cio_metrics(NULL, veto_path, &m) == 0);
    CHECK(m.has_total_equity == 0);
    CHECK_NEAR(m.total_pnl, 0.0, 1e-12);
    CHECK(m.trades_executed == 0);
    CHECK(m.has_avg_slippage == 0);
    CHECK(strcmp(m.error, "Broker unavailable") == 0);
    CHECK(m.vetoes_triggered == 7);
    unlink(veto_path);
}

int main(void) {
    test_slippage();
    test_broker();
    test_exec_algos();
    test_cio();
    if (g_failures > 0) {
        fprintf(stderr, "%d of %d checks FAILED\n", g_failures, g_checks);
        return 1;
    }
    printf("[OK] all C broker tests passed (%d assertions)\n", g_checks);
    return 0;
}
