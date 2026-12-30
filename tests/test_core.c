/* C core test suite.
 *
 * Cases are ported from cpp/tests/test_feature_engine.cpp,
 * cpp/tests/test_risk_engine.cpp, tests/test_risk_engine.py,
 * tests/test_validation.py, tests/test_black_scholes.py, and
 * nexus/tests/test_lob.cpp. Golden values for validation and Black-Scholes
 * were recorded from the Python implementation before the port.
 */
#include "quantcore/black_scholes.h"
#include "quantcore/feature_engine.h"
#include "quantcore/risk_engine.h"
#include "quantcore/validation.h"
#include "nexus/limit_order_book.h"

#include <float.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

static int g_checks = 0;
static int g_failures = 0;

#define CHECK(cond)                                                            \
    do {                                                                       \
        ++g_checks;                                                            \
        if (!(cond)) {                                                         \
            fprintf(stderr, "FAILED: %s\n  at %s:%d\n", #cond, __FILE__, __LINE__); \
            ++g_failures;                                                      \
        }                                                                      \
    } while (0)

#define CHECK_NEAR(a, b, tol)                                                  \
    do {                                                                       \
        ++g_checks;                                                            \
        const double _a = (double)(a);                                         \
        const double _b = (double)(b);                                         \
        if (!(fabs(_a - _b) <= (tol))) {                                       \
            fprintf(stderr, "FAILED: |%.12g - %.12g| > %g\n  at %s:%d\n", _a,  \
                    _b, (double)(tol), __FILE__, __LINE__);                    \
            ++g_failures;                                                      \
        }                                                                      \
    } while (0)

/* ------------------------------------------------------------ feature engine */

static void test_rolling_mean(void) {
    const double d[] = {1, 2, 3, 4, 5};
    double r[5];
    qc_rolling_mean(d, 5, 3, r);
    CHECK(isnan(r[0]));
    CHECK(isnan(r[1]));
    CHECK_NEAR(r[2], 2.0, 1e-12);
    CHECK_NEAR(r[3], 3.0, 1e-12);
    CHECK_NEAR(r[4], 4.0, 1e-12);

    qc_rolling_mean(d, 5, 0, r);
    for (int i = 0; i < 5; ++i) CHECK(isnan(r[i]));

    qc_rolling_mean(d, 0, 3, r); /* empty: nothing written, no crash */
}

static void test_rolling_std_and_zscore(void) {
    const double d[] = {1, 2, 3, 2, 1};
    double s[5], z[5];
    qc_rolling_std(d, 5, 3, s);
    qc_rolling_zscore(d, 5, 3, z);

    CHECK(isnan(s[1]));
    CHECK_NEAR(s[2], 1.0, 1e-12);
    CHECK_NEAR(s[3], 0.577350269, 1e-9);
    CHECK_NEAR(s[4], 1.0, 1e-12);

    CHECK(isnan(z[1]));
    CHECK_NEAR(z[2], 1.0, 1e-12);
    CHECK_NEAR(z[3], -0.577350269, 1e-9);
    CHECK_NEAR(z[4], -1.0, 1e-12);

    const double flat[] = {7, 7, 7, 7};
    qc_rolling_zscore(flat, 4, 2, z);
    for (int i = 1; i < 4; ++i) CHECK_NEAR(z[i], 0.0, 1e-12);
}

static void test_order_book_imbalance(void) {
    const double bid[] = {3}, ask[] = {1};
    double r[1];
    qc_order_book_imbalance(bid, ask, 1, r);
    CHECK_NEAR(r[0], 0.5, 1e-12);

    const double zero[] = {0, 0};
    double z[2];
    qc_order_book_imbalance(zero, zero, 2, z);
    CHECK_NEAR(z[0], 0.0, 1e-12);
    CHECK_NEAR(z[1], 0.0, 1e-12);

    qc_queue_imbalance(bid, ask, 1, r);
    CHECK_NEAR(r[0], 0.5, 1e-12);
}

static void test_cumulative_delta(void) {
    const double sv[] = {1, -1, 1, -1};
    double r[4];
    qc_cumulative_delta(sv, 4, r);
    CHECK_NEAR(r[0], 1.0, 1e-12);
    CHECK_NEAR(r[1], 0.0, 1e-12);
    CHECK_NEAR(r[2], 1.0, 1e-12);
    CHECK_NEAR(r[3], 0.0, 1e-12);
}

static void test_delta_imbalance(void) {
    const double buy[] = {70, 30}, sell[] = {30, 70};
    double r[2];
    qc_delta_imbalance(buy, sell, 2, r);
    CHECK_NEAR(r[0], 0.4, 1e-12);
    CHECK_NEAR(r[1], -0.4, 1e-12);
}

static void test_kyle_lambda(void) {
    const double dp[] = {1, 1, 1, 1};
    const double dv[] = {2, 2, 2, 2};
    double r[4];
    qc_kyle_lambda(dp, dv, 4, 4, r);
    CHECK(isnan(r[0]));
    CHECK_NEAR(r[3], 0.5, 1e-12);

    const double zero_dv[] = {0, 0, 0, 0};
    qc_kyle_lambda(dp, zero_dv, 4, 4, r);
    CHECK_NEAR(r[3], 0.0, 1e-12);

    const double dp2[] = {1, 1}, dv2[] = {1, 1};
    qc_kyle_lambda(dp2, dv2, 2, 5, r);
    CHECK(isnan(r[0]));
    CHECK(isnan(r[1]));
}

static void test_effective_spread_bps(void) {
    const double prices[] = {101}, mids[] = {100};
    double r[1];
    qc_effective_spread_bps(prices, mids, 1, r);
    CHECK_NEAR(r[0], 200.0, 1e-9);

    const double zm[] = {0};
    qc_effective_spread_bps(prices, zm, 1, r);
    CHECK_NEAR(r[0], 0.0, 1e-12);
}

static void test_vpin(void) {
    const double buy1[] = {10, 20}, sell1[] = {0, 0};
    CHECK_NEAR(qc_vpin(buy1, sell1, 2, 2), 1.0, 1e-12);
    const double buy2[] = {10, 10}, sell2[] = {10, 10};
    CHECK_NEAR(qc_vpin(buy2, sell2, 2, 2), 0.0, 1e-12);
    CHECK_NEAR(qc_vpin(buy1, sell1, 0, 5), 0.0, 1e-12);
    const double b3[] = {1, 2}, s3[] = {3, 4};
    CHECK_NEAR(qc_vpin(b3, s3, 2, 0), 0.0, 1e-12);
}

static void test_intraday_volume_profile(void) {
    const double prices[] = {10, 10, 20};
    const double volumes[] = {100, 100, 100};
    qc_volume_profile_t vp;
    CHECK(qc_intraday_volume_profile(prices, volumes, 3, 2, &vp) == 0);
    CHECK(vp.n_levels == 2);
    CHECK_NEAR(vp.poc, 12.5, 1e-12);
    CHECK(vp.levels[0].is_poc);
    CHECK_NEAR(vp.levels[0].volume, 200.0, 1e-12);
    CHECK_NEAR(vp.levels[1].volume, 100.0, 1e-12);
    CHECK_NEAR(vp.val, 12.5, 1e-12);
    CHECK_NEAR(vp.vah, 17.5, 1e-12);
    CHECK(vp.levels[0].in_value_area);
    CHECK(vp.levels[1].in_value_area);

    const double flat_p[] = {50, 50}, flat_v[] = {10, 10};
    CHECK(qc_intraday_volume_profile(flat_p, flat_v, 2, 4, &vp) == 0);
    CHECK_NEAR(vp.poc, 50.0, 1e-12);
    CHECK_NEAR(vp.val, 50.0, 1e-12);
    CHECK_NEAR(vp.vah, 50.0, 1e-12);
    CHECK(vp.n_levels == 0);

    CHECK(qc_intraday_volume_profile(prices, volumes, 0, 4, &vp) == 0);
    CHECK(vp.n_levels == 0);
    CHECK(qc_intraday_volume_profile(prices, volumes, 3, 0, &vp) == -1);
    CHECK(qc_intraday_volume_profile(prices, volumes, 3, QC_MAX_VP_BINS + 1, &vp) == -1);
}

static void test_rvol(void) {
    const double today[] = {100}, avg[] = {50};
    double r[1];
    qc_rvol(today, avg, 1, r);
    CHECK_NEAR(r[0], 2.0, 1e-12);
    const double zero[] = {0};
    qc_rvol(today, zero, 1, r);
    CHECK_NEAR(r[0], 1.0, 1e-12);
}

static void test_aggregate_ticks_to_bars(void) {
    const int64_t s = 1000000000LL;
    qc_tick_t ticks[4];
    memset(ticks, 0, sizeof(ticks));
    ticks[0].timestamp_ns = 0;
    ticks[0].price = 100.0;
    ticks[0].volume = 1.0;
    ticks[1].timestamp_ns = s / 2;
    ticks[1].price = 101.0;
    ticks[1].volume = 2.0;
    ticks[2].timestamp_ns = s;
    ticks[2].price = 102.0;
    ticks[2].volume = 1.0;
    ticks[3].timestamp_ns = 5 * s / 2;
    ticks[3].price = 105.0;
    ticks[3].volume = 3.0;

    qc_bar_t bars[4];
    const size_t count = qc_aggregate_ticks_to_bars(ticks, 4, s, bars, 4);
    CHECK(count == 3);
    CHECK(bars[0].timestamp_ns == 0);
    CHECK_NEAR(bars[0].open, 100.0, 1e-12);
    CHECK_NEAR(bars[0].high, 101.0, 1e-12);
    CHECK_NEAR(bars[0].low, 100.0, 1e-12);
    CHECK_NEAR(bars[0].close, 101.0, 1e-12);
    CHECK_NEAR(bars[0].volume, 3.0, 1e-12);

    CHECK(bars[1].timestamp_ns == s);
    CHECK_NEAR(bars[1].high, 102.0, 1e-12);
    CHECK_NEAR(bars[1].volume, 1.0, 1e-12);

    CHECK(bars[2].timestamp_ns == 2 * s);
    CHECK_NEAR(bars[2].close, 105.0, 1e-12);
    CHECK_NEAR(bars[2].volume, 3.0, 1e-12);

    CHECK(qc_aggregate_ticks_to_bars(ticks, 0, s, bars, 4) == 0);
    CHECK(qc_aggregate_ticks_to_bars(ticks, 4, 0, bars, 4) == 0);
    CHECK(qc_aggregate_ticks_to_bars(ticks, 4, s, bars, 2) == (size_t)-1);
}

static void test_parkinson(void) {
    const double h100[] = {100}, l100[] = {100};
    CHECK_NEAR(qc_parkinson_volatility(h100, l100, 1, 1), 0.0, 1e-12);

    const double h101[] = {101};
    const double hl = log(101.0 / 100.0);
    const double expected = hl / sqrt(4.0 * log(2.0));
    CHECK_NEAR(qc_parkinson_volatility(h101, l100, 1, 1), expected, 1e-12);

    const double bad_h[] = {-1, 0}, bad_l[] = {-1, 0};
    CHECK_NEAR(qc_parkinson_volatility(bad_h, bad_l, 2, 2), 0.0, 1e-12);
    CHECK_NEAR(qc_parkinson_volatility(h101, l100, 1, 5), 0.0, 1e-12);
}

static void test_garman_klass(void) {
    const double o[] = {100.0}, h[] = {101.0}, l[] = {99.0}, c[] = {100.5};
    const double hl = log(101.0 / 99.0);
    const double co = log(100.5 / 100.0);
    const double per_bar = 0.5 * hl * hl - (2.0 * log(2.0) - 1.0) * co * co;
    const double expected = sqrt(per_bar);
    const double v = qc_garman_klass_volatility(o, h, l, c, 1, 1);
    CHECK_NEAR(v, expected, 1e-12);
    CHECK(v >= 0.0);

    const double one[] = {1};
    CHECK_NEAR(qc_garman_klass_volatility(one, one, one, one, 1, 5), 0.0, 1e-12);
    CHECK_NEAR(qc_garman_klass_volatility(o, h, l, c, 0, 1), 0.0, 1e-12);
}

/* --------------------------------------------------------------- risk engine */

static const int64_t NS_PER_DAY = 86400LL * 1000000000LL;
static const int64_t FLAT_DEADLINE_NS = (15LL * 3600 + 55LL * 60) * 1000000000LL;
static const int64_t AFTER_DEADLINE_NS = 16LL * 3600 * 1000000000LL;
static const int64_t BEFORE_DEADLINE_NS = 15LL * 3600 * 1000000000LL;

static void set_symbol(char *dst, const char *src) {
    memset(dst, 0, QC_MAX_SYMBOL);
    snprintf(dst, QC_MAX_SYMBOL, "%s", src);
}

static qc_risk_config_t make_config(void) {
    qc_risk_config_t cfg;
    qc_risk_config_defaults(&cfg);
    cfg.flat_deadline_ns = FLAT_DEADLINE_NS;
    return cfg;
}

static qc_portfolio_t make_portfolio(int64_t ts, double equity) {
    qc_portfolio_t p;
    memset(&p, 0, sizeof(p));
    p.timestamp_ns = ts;
    p.total_equity = equity;
    p.cash = equity;
    return p;
}

static qc_order_t make_order(qc_side_t side, double qty, double price) {
    qc_order_t o;
    memset(&o, 0, sizeof(o));
    o.id = 1;
    set_symbol(o.symbol, "AAPL");
    o.side = side;
    o.type = QC_ORDER_MARKET;
    o.quantity = qty;
    o.has_limit_price = true;
    o.limit_price = price;
    return o;
}

static void put_position(qc_portfolio_t *pf, qc_position_t *pos, double qty, double cost) {
    memset(pos, 0, sizeof(*pos));
    set_symbol(pos->symbol, "AAPL");
    pos->quantity = qty;
    pos->average_cost = cost;
    pf->positions = pos;
    pf->n_positions = 1;
}

static bool reason_has(const qc_risk_result_t *res, const char *needle) {
    return strstr(res->reason, needle) != NULL;
}

static void test_risk_flat_deadline(void) {
    qc_risk_engine_t engine;
    qc_risk_config_t cfg = make_config();
    qc_portfolio_t pf;
    qc_position_t pos;
    qc_order_t order;

    /* New position after 15:55 is rejected. */
    qc_risk_engine_init(&engine, &cfg);
    pf = make_portfolio(AFTER_DEADLINE_NS, 100000.0);
    order = make_order(QC_SIDE_BUY, 10, 100.0);
    qc_risk_result_t res = qc_risk_engine_check_order(&engine, &order, &pf, 0.0);
    CHECK(res.decision == QC_RISK_REJECT);
    CHECK(reason_has(&res, "no new positions"));
    qc_risk_engine_destroy(&engine);

    /* Adding to an existing long is rejected. */
    qc_risk_engine_init(&engine, &cfg);
    pf = make_portfolio(AFTER_DEADLINE_NS, 100000.0);
    put_position(&pf, &pos, 100.0, 100.0);
    order = make_order(QC_SIDE_BUY, 50, 100.0);
    res = qc_risk_engine_check_order(&engine, &order, &pf, 0.0);
    CHECK(res.decision == QC_RISK_REJECT);
    CHECK(reason_has(&res, "only reducing"));
    qc_risk_engine_destroy(&engine);

    /* Closing a long is approved. */
    qc_risk_engine_init(&engine, &cfg);
    pf = make_portfolio(AFTER_DEADLINE_NS, 100000.0);
    put_position(&pf, &pos, 100.0, 100.0);
    order = make_order(QC_SIDE_SELL, 100, 100.0);
    res = qc_risk_engine_check_order(&engine, &order, &pf, 0.0);
    CHECK(res.decision == QC_RISK_APPROVE);
    qc_risk_engine_destroy(&engine);

    /* Partial close is approved. */
    qc_risk_engine_init(&engine, &cfg);
    pf = make_portfolio(AFTER_DEADLINE_NS, 100000.0);
    put_position(&pf, &pos, 20.0, 100.0);
    order = make_order(QC_SIDE_SELL, 10, 100.0);
    res = qc_risk_engine_check_order(&engine, &order, &pf, 0.0);
    CHECK(res.decision == QC_RISK_APPROVE);
    qc_risk_engine_destroy(&engine);

    /* Overselling flips short: new exposure, rejected. */
    qc_risk_engine_init(&engine, &cfg);
    pf = make_portfolio(AFTER_DEADLINE_NS, 100000.0);
    put_position(&pf, &pos, 100.0, 100.0);
    order = make_order(QC_SIDE_SELL, 150, 100.0);
    res = qc_risk_engine_check_order(&engine, &order, &pf, 0.0);
    CHECK(res.decision == QC_RISK_REJECT);
    CHECK(reason_has(&res, "only reducing"));
    qc_risk_engine_destroy(&engine);

    /* Covering a short is approved. */
    qc_risk_engine_init(&engine, &cfg);
    pf = make_portfolio(AFTER_DEADLINE_NS, 100000.0);
    put_position(&pf, &pos, -100.0, 100.0);
    order = make_order(QC_SIDE_BUY, 100, 100.0);
    res = qc_risk_engine_check_order(&engine, &order, &pf, 0.0);
    CHECK(res.decision == QC_RISK_APPROVE);
    qc_risk_engine_destroy(&engine);

    /* Adding to a short is rejected. */
    qc_risk_engine_init(&engine, &cfg);
    pf = make_portfolio(AFTER_DEADLINE_NS, 100000.0);
    put_position(&pf, &pos, -100.0, 100.0);
    order = make_order(QC_SIDE_SELL, 50, 100.0);
    res = qc_risk_engine_check_order(&engine, &order, &pf, 0.0);
    CHECK(res.decision == QC_RISK_REJECT);
    CHECK(reason_has(&res, "only reducing"));
    qc_risk_engine_destroy(&engine);

    /* Before the deadline a new position is approved. */
    qc_risk_engine_init(&engine, &cfg);
    pf = make_portfolio(BEFORE_DEADLINE_NS, 100000.0);
    order = make_order(QC_SIDE_BUY, 10, 100.0);
    res = qc_risk_engine_check_order(&engine, &order, &pf, 0.0);
    CHECK(res.decision == QC_RISK_APPROVE);
    qc_risk_engine_destroy(&engine);
}

static void test_risk_consecutive_losses_halt(void) {
    qc_risk_config_t cfg = make_config();
    cfg.max_consecutive_losses = 5;
    qc_risk_engine_t engine;
    qc_risk_engine_init(&engine, &cfg);
    qc_portfolio_t pf = make_portfolio(BEFORE_DEADLINE_NS, 100000.0);
    qc_order_t order = make_order(QC_SIDE_BUY, 10, 100.0);

    for (int i = 0; i < 4; ++i) {
        qc_risk_engine_record_trade_result(&engine, false, "AAPL", BEFORE_DEADLINE_NS);
    }
    CHECK(qc_risk_engine_consecutive_losses(&engine) == 4);
    CHECK(qc_risk_engine_check_order(&engine, &order, &pf, 0.0).decision == QC_RISK_APPROVE);

    qc_risk_engine_record_trade_result(&engine, false, "AAPL", BEFORE_DEADLINE_NS);
    CHECK(qc_risk_engine_is_halted(&engine));
    qc_risk_result_t halted = qc_risk_engine_check_order(&engine, &order, &pf, 0.0);
    CHECK(halted.decision == QC_RISK_REJECT);
    CHECK(reason_has(&halted, "Trading halted"));

    qc_risk_engine_reset_halt(&engine);
    CHECK(!qc_risk_engine_is_halted(&engine));
    CHECK(qc_risk_engine_consecutive_losses(&engine) == 0);
    qc_risk_engine_destroy(&engine);
}

static void test_risk_max_trades_per_day(void) {
    qc_risk_config_t cfg = make_config();
    cfg.max_trades_per_day = 50;
    qc_risk_engine_t engine;
    qc_risk_engine_init(&engine, &cfg);
    qc_portfolio_t pf = make_portfolio(BEFORE_DEADLINE_NS, 100000.0);
    qc_order_t order = make_order(QC_SIDE_BUY, 10, 100.0);

    for (int i = 0; i < 50; ++i) {
        qc_risk_engine_record_trade_result(&engine, true, "AAPL", BEFORE_DEADLINE_NS);
    }
    CHECK(qc_risk_engine_trades_today(&engine) == 50);
    qc_risk_result_t res = qc_risk_engine_check_order(&engine, &order, &pf, 0.0);
    CHECK(res.decision == QC_RISK_REJECT);
    CHECK(reason_has(&res, "Max trades per day"));
    qc_risk_engine_destroy(&engine);
}

static void test_risk_concentration_limit(void) {
    qc_risk_engine_t engine;
    qc_risk_config_t cfg = make_config();
    qc_risk_engine_init(&engine, &cfg);
    qc_portfolio_t pf = make_portfolio(BEFORE_DEADLINE_NS, 100000.0);

    qc_order_t small = make_order(QC_SIDE_BUY, 10, 100.0);
    CHECK(qc_risk_engine_check_order(&engine, &small, &pf, 0.0).decision == QC_RISK_APPROVE);

    qc_order_t big = make_order(QC_SIDE_BUY, 100, 100.0);
    qc_risk_result_t res = qc_risk_engine_check_order(&engine, &big, &pf, 0.0);
    CHECK(res.decision == QC_RISK_REJECT);
    CHECK(reason_has(&res, "exceeds limit"));
    qc_risk_engine_destroy(&engine);
}

static void test_risk_daily_loss_halt(void) {
    qc_risk_engine_t engine;
    qc_risk_config_t cfg = make_config();
    qc_risk_engine_init(&engine, &cfg);
    qc_portfolio_t pf = make_portfolio(BEFORE_DEADLINE_NS, 100000.0);
    qc_order_t order = make_order(QC_SIDE_BUY, 10, 100.0);

    CHECK(qc_risk_engine_check_order(&engine, &order, &pf, 0.0).decision == QC_RISK_APPROVE);
    pf.total_equity = 96000.0; /* -4% vs day start, above the 3% daily cap */
    qc_risk_result_t res = qc_risk_engine_check_order(&engine, &order, &pf, 0.0);
    CHECK(res.decision == QC_RISK_HALT_TRADING);
    CHECK(qc_risk_engine_is_halted(&engine));
    qc_risk_engine_destroy(&engine);
}

static void test_risk_missing_price_rejected(void) {
    qc_risk_engine_t engine;
    qc_risk_config_t cfg = make_config();
    qc_risk_engine_init(&engine, &cfg);
    qc_portfolio_t pf = make_portfolio(BEFORE_DEADLINE_NS, 100000.0);
    qc_order_t order = make_order(QC_SIDE_BUY, 10, 100.0);
    order.has_limit_price = false;

    qc_risk_result_t res = qc_risk_engine_check_order(&engine, &order, &pf, 0.0);
    CHECK(res.decision == QC_RISK_REJECT);
    CHECK(reason_has(&res, "Missing market price"));
    qc_risk_engine_destroy(&engine);
}

static void test_risk_trade_counters_reset_on_new_day(void) {
    qc_risk_engine_t engine;
    qc_risk_config_t cfg = make_config();
    qc_risk_engine_init(&engine, &cfg);

    for (int i = 0; i < 10; ++i) {
        qc_risk_engine_record_trade_result(&engine, true, "AAPL", BEFORE_DEADLINE_NS);
    }
    CHECK(qc_risk_engine_trades_today(&engine) == 10);

    qc_portfolio_t next_day = make_portfolio(BEFORE_DEADLINE_NS + NS_PER_DAY, 100000.0);
    qc_risk_engine_update_portfolio(&engine, &next_day);
    CHECK(qc_risk_engine_trades_today(&engine) == 0);
    qc_risk_engine_destroy(&engine);
}

static void test_risk_market_order_with_reference_price(void) {
    qc_risk_engine_t engine;
    qc_risk_config_t cfg = make_config();
    qc_risk_engine_init(&engine, &cfg);
    qc_portfolio_t pf = make_portfolio(BEFORE_DEADLINE_NS, 100000.0);
    qc_order_t order = make_order(QC_SIDE_BUY, 10, 100.0);
    order.has_limit_price = false;
    CHECK(qc_risk_engine_check_order(&engine, &order, &pf, 100.0).decision == QC_RISK_APPROVE);
    qc_risk_engine_destroy(&engine);

    /* Concentration uses reference_price for MARKET orders too. */
    qc_risk_engine_init(&engine, &cfg);
    qc_order_t big = make_order(QC_SIDE_BUY, 100, 100.0);
    big.has_limit_price = false;
    qc_risk_result_t res = qc_risk_engine_check_order(&engine, &big, &pf, 100.0);
    CHECK(res.decision == QC_RISK_REJECT);
    CHECK(reason_has(&res, "exceeds limit"));
    qc_risk_engine_destroy(&engine);
}

static void test_risk_tz_offset_shifts_flat_deadline(void) {
    const int64_t ts_2000_utc = 20LL * 3600 * 1000000000LL; /* 15:00 EST */
    qc_portfolio_t pf = make_portfolio(ts_2000_utc, 100000.0);
    qc_order_t order = make_order(QC_SIDE_BUY, 10, 100.0);

    qc_risk_config_t et_cfg = make_config();
    et_cfg.tz_offset_minutes = -300;
    qc_risk_engine_t et_engine;
    qc_risk_engine_init(&et_engine, &et_cfg);
    CHECK(qc_risk_is_flat_deadline(&et_engine, ts_2000_utc) == 0);
    CHECK(qc_risk_engine_check_order(&et_engine, &order, &pf, 0.0).decision == QC_RISK_APPROVE);
    qc_risk_engine_destroy(&et_engine);

    qc_risk_config_t utc_cfg = make_config();
    utc_cfg.tz_offset_minutes = 0;
    qc_risk_engine_t utc_engine;
    qc_risk_engine_init(&utc_engine, &utc_cfg);
    CHECK(qc_risk_is_flat_deadline(&utc_engine, ts_2000_utc) == 1);
    CHECK(qc_risk_engine_check_order(&utc_engine, &order, &pf, 0.0).decision == QC_RISK_REJECT);
    qc_risk_engine_destroy(&utc_engine);
}

static void test_risk_record_order_filled_limit(void) {
    qc_risk_config_t cfg = make_config();
    cfg.max_trades_per_day = 2;
    qc_risk_engine_t engine;
    qc_risk_engine_init(&engine, &cfg);
    qc_portfolio_t pf = make_portfolio(BEFORE_DEADLINE_NS, 100000.0);
    qc_order_t order = make_order(QC_SIDE_BUY, 10, 100.0);

    qc_risk_engine_record_order_filled(&engine, BEFORE_DEADLINE_NS);
    qc_risk_engine_record_order_filled(&engine, BEFORE_DEADLINE_NS);
    CHECK(qc_risk_engine_trades_today(&engine) == 2);
    qc_risk_result_t res = qc_risk_engine_check_order(&engine, &order, &pf, 0.0);
    CHECK(res.decision == QC_RISK_REJECT);
    CHECK(reason_has(&res, "Max trades per day"));
    qc_risk_engine_destroy(&engine);
}

static void test_risk_covering_short_counts_as_reducing(void) {
    qc_risk_config_t cfg = make_config(); /* max_position_pct = 0.05 */
    qc_risk_engine_t engine;
    qc_risk_engine_init(&engine, &cfg);
    qc_portfolio_t pf = make_portfolio(BEFORE_DEADLINE_NS, 100000.0);
    qc_position_t pos;
    put_position(&pf, &pos, -20.0, 100.0);

    /* Old behaviour charged the buy-back as 40% new exposure and rejected. */
    qc_order_t cover = make_order(QC_SIDE_BUY, 20, 100.0);
    qc_risk_result_t res = qc_risk_engine_check_order(&engine, &cover, &pf, 0.0);
    CHECK(res.decision == QC_RISK_APPROVE);
    qc_risk_engine_destroy(&engine);
}

/* ------------------------------------------------------ validation and decay */

static void test_validation(void) {
    qc_dsr_result_t r;

    CHECK(qc_deflated_sharpe_ratio(2.5, 10, 0.0, 3.0, 252, -1, &r) == 0);
    CHECK(r.is_significant);
    CHECK(r.dsr_probability > 0.90);
    CHECK(r.legacy_fallback);
    CHECK(r.variance_denominator_T == 252);
    CHECK_NEAR(r.observed_sr, 2.5, 1e-12);
    CHECK_NEAR(r.expected_max_sr_noise, 1.416, 1e-9);
    CHECK_NEAR(r.dsr_probability, 1.0, 1e-9);

    CHECK(qc_deflated_sharpe_ratio(0.5, 100, 0.0, 3.0, 252, -1, &r) == 0);
    CHECK(!r.is_significant);
    CHECK_NEAR(r.expected_max_sr_noise, 2.404, 1e-9);
    CHECK_NEAR(r.dsr_probability, 0.0, 1e-9);

    CHECK(qc_deflated_sharpe_ratio(1.2, 5, -0.3, 4.0, 252, 252, &r) == 0);
    CHECK_NEAR(r.expected_max_sr_noise, 1.021, 1e-9);
    CHECK_NEAR(r.dsr_probability, 0.9657, 1e-9);
    CHECK(r.is_significant);
    CHECK(!r.legacy_fallback);
    CHECK(r.variance_denominator_T == 252);

    CHECK(qc_deflated_sharpe_ratio(1.0, 0, 0.0, 3.0, 252, -1, &r) == -1);
    CHECK(qc_deflated_sharpe_ratio(1.0, 10, 0.0, 3.0, 252, 1, &r) == -1);
    CHECK(qc_deflated_sharpe_ratio(1.0, 1, 0.0, 3.0, 252, 100, &r) == 0);
    CHECK_NEAR(r.expected_max_sr_noise, 0.0, 1e-12);

    const double rets[] = {0.01, -0.02, 0.03, 0.01, -0.01, 0.02};
    const double sig[] = {1.0, 2.0, 1.0, 0.0, -1.0, 2.0};
    qc_decay_point_t pts[4];
    const size_t count = qc_signal_decay(rets, sig, 6, 4, pts, 4);
    CHECK(count == 4);
    CHECK(pts[0].lag == 1);
    CHECK(pts[1].lag == 2);
    CHECK_NEAR(pts[0].correlation, 0.1269, 1e-9);
    CHECK_NEAR(pts[1].correlation, -0.239, 1e-9);
    CHECK_NEAR(pts[2].correlation, -0.9449, 1e-9);
    CHECK_NEAR(pts[3].correlation, 0.0, 1e-12);

    /* NaN inputs are skipped; constant signal has zero correlation. */
    const double nan_rets[] = {0.01, NAN, 0.03, 0.02, 0.01};
    const double const_sig[] = {1.0, 1.0, 1.0, 1.0, 1.0};
    const size_t n2 = qc_signal_decay(nan_rets, const_sig, 5, 3, pts, 4);
    CHECK(n2 >= 1);
    for (size_t i = 0; i < n2; ++i) CHECK_NEAR(pts[i].correlation, 0.0, 1e-12);
}

/* ------------------------------------------------------------- Black-Scholes */

static void test_black_scholes(void) {
    double call = 0.0, put = 0.0;
    CHECK(qc_bs_price(100, 100, 1.0, 0.05, 0.2, QC_OPT_CALL, &call) == 0);
    CHECK(qc_bs_price(100, 100, 1.0, 0.05, 0.2, QC_OPT_PUT, &put) == 0);
    CHECK_NEAR(call, 10.450583572185565, 1e-9);
    CHECK_NEAR(put, 5.573526022256971, 1e-9);

    /* Put-call parity: C - P = S - K * e^(-rT). */
    CHECK_NEAR(call - put, 100.0 - 100.0 * exp(-0.05 * 1.0), 1e-5);

    double call2 = 0.0, put2 = 0.0;
    CHECK(qc_bs_price(90, 100, 0.5, 0.03, 0.25, QC_OPT_CALL, &call2) == 0);
    CHECK_NEAR(call2, 3.228954056876127, 1e-9);
    CHECK(qc_bs_price(110, 100, 0.25, 0.01, 0.4, QC_OPT_PUT, &put2) == 0);
    CHECK_NEAR(put2, 4.204386620715404, 1e-9);

    qc_bs_greeks_t g;
    CHECK(qc_bs_greeks(100, 100, 1.0, 0.05, 0.2, QC_OPT_CALL, QC_THETA_CALENDAR, &g) == 0);
    CHECK(g.delta >= 0.0 && g.delta <= 1.0);
    CHECK_NEAR(g.delta, 0.6368306511756191, 1e-9);
    CHECK_NEAR(g.gamma, 0.018762017345846895, 1e-9);
    CHECK_NEAR(g.vega, 37.52403469169379, 1e-9);
    CHECK_NEAR(g.vega_1pct, 0.3752403469169379, 1e-9);
    CHECK_NEAR(g.theta, -0.01757267820941972, 1e-9);
    CHECK_NEAR(g.theta_calendar, -0.01757267820941972, 1e-9);
    CHECK_NEAR(g.theta_trading, -0.02545249026364364, 1e-9);
    CHECK_NEAR(g.rho, 53.232481545376345, 1e-9);
    CHECK_NEAR(g.rho_1pct, 0.5323248154537634, 1e-9);

    CHECK(qc_bs_greeks(100, 100, 1.0, 0.05, 0.2, QC_OPT_PUT, QC_THETA_TRADING, &g) == 0);
    CHECK(g.delta >= -1.0 && g.delta <= 0.0);
    CHECK_NEAR(g.delta, -0.3631693488243809, 1e-9);
    CHECK_NEAR(g.theta, -0.0065788905711691515, 1e-9);
    CHECK_NEAR(g.theta_trading, -0.0065788905711691515, 1e-9);
    CHECK_NEAR(g.rho, -41.89046090469506, 1e-9);
    CHECK_NEAR(g.rho_1pct, -0.4189046090469506, 1e-9);

    double dummy = 0.0;
    CHECK(qc_bs_price(0, 100, 1.0, 0.05, 0.2, QC_OPT_CALL, &dummy) == -1);
    CHECK(qc_bs_price(100, 100, 1.0, 0.05, 0.0, QC_OPT_CALL, &dummy) == -1);
    CHECK(qc_bs_price(100, 100, 1.0, 0.05, 0.2, (qc_option_type_t)7, &dummy) == -1);
    CHECK(qc_bs_price(100, 100, 0.0, 0.05, 0.2, QC_OPT_CALL, &dummy) == 0);
    CHECK(isfinite(dummy) && dummy >= 0.0);
    CHECK(qc_bs_greeks(100, 100, 1.0, 0.05, 0.2, QC_OPT_CALL, (qc_theta_convention_t)9, &g) == -1);
}

/* ------------------------------------------------------------ order book */

static nexus_lob_t g_lob;

static nexus_event_t make_ev(nexus_side_t side, double price, double qty) {
    nexus_event_t ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = NEXUS_EVENT_ORDER_BOOK_UPDATE;
    ev.side = side;
    ev.price = price;
    ev.quantity = qty;
    return ev;
}

static void test_lob(void) {
    memset(&g_lob, 0, sizeof(g_lob));
    nexus_lob_t *lob = &g_lob;

    nexus_event_t ev = make_ev(NEXUS_SIDE_BUY, 100.0, 500.0);
    nexus_lob_update(lob, &ev);
    ev = make_ev(NEXUS_SIDE_BUY, 100.5, 300.0);
    nexus_lob_update(lob, &ev);
    ev = make_ev(NEXUS_SIDE_SELL, 101.5, 200.0);
    nexus_lob_update(lob, &ev);
    ev = make_ev(NEXUS_SIDE_SELL, 101.0, 400.0);
    nexus_lob_update(lob, &ev);
    CHECK(nexus_lob_best_bid(lob) == 100.5);
    CHECK(nexus_lob_best_ask(lob) == 101.0);
    CHECK(nexus_lob_bid_levels(lob) == 2);
    CHECK(nexus_lob_ask_levels(lob) == 2);

    /* Volume aggregates at a price; best does not move. */
    ev = make_ev(NEXUS_SIDE_BUY, 100.5, 200.0);
    nexus_lob_update(lob, &ev);
    CHECK(nexus_lob_best_bid(lob) == 100.5);
    CHECK_NEAR(lob->bids[0].total_volume, 500.0, 1e-12);

    /* Cancel the best bid: best walks back. */
    ev = make_ev(NEXUS_SIDE_BUY, 100.5, 0.0);
    nexus_lob_update(lob, &ev);
    CHECK(nexus_lob_best_bid(lob) == 100.0);

    /* Prices that collided under the old hash map. */
    memset(&g_lob, 0, sizeof(g_lob));
    ev = make_ev(NEXUS_SIDE_BUY, 65000.0, 100.0);
    nexus_lob_update(lob, &ev);
    ev = make_ev(NEXUS_SIDE_BUY, 65050.0, 100.0);
    nexus_lob_update(lob, &ev);
    ev = make_ev(NEXUS_SIDE_SELL, 65100.0, 100.0);
    nexus_lob_update(lob, &ev);
    CHECK(nexus_lob_best_bid(lob) == 65050.0);
    ev = make_ev(NEXUS_SIDE_BUY, 65050.0, 0.0);
    nexus_lob_update(lob, &ev);
    CHECK(nexus_lob_best_bid(lob) == 65000.0);

    /* Spread math: (101 - 99) / 99 * 10000 ~= 202.02 bps. */
    memset(&g_lob, 0, sizeof(g_lob));
    ev = make_ev(NEXUS_SIDE_BUY, 99.0, 100.0);
    nexus_lob_update(lob, &ev);
    ev = make_ev(NEXUS_SIDE_SELL, 101.0, 100.0);
    nexus_lob_update(lob, &ev);
    CHECK(fabs(nexus_lob_spread_bps(lob) - 202.02) < 0.5);

    /* Empty book is safe; garbage events are ignored. */
    memset(&g_lob, 0, sizeof(g_lob));
    CHECK(nexus_lob_best_bid(lob) == 0.0);
    CHECK(nexus_lob_spread_bps(lob) == 0.0);
    ev = make_ev(NEXUS_SIDE_BUY, -5.0, 100.0);
    nexus_lob_update(lob, &ev);
    ev = make_ev(NEXUS_SIDE_BUY, 0.0, 100.0);
    nexus_lob_update(lob, &ev);
    CHECK(nexus_lob_best_bid(lob) == 0.0);

    /* Cancel of a missing level does nothing. */
    ev = make_ev(NEXUS_SIDE_BUY, 99.99, 0.0);
    nexus_lob_update(lob, &ev);
    CHECK(nexus_lob_bid_levels(lob) == 0);

    /* Level cap: only the 1024 best bids survive, worst are pruned. */
    memset(&g_lob, 0, sizeof(g_lob));
    for (int i = 1; i <= 1030; ++i) {
        ev = make_ev(NEXUS_SIDE_BUY, (double)i * 0.01, 10.0);
        nexus_lob_update(lob, &ev);
    }
    CHECK(nexus_lob_bid_levels(lob) == NEXUS_MAX_LEVELS_PER_SIDE);
    CHECK_NEAR(nexus_lob_best_bid(lob), 10.30, 1e-9);
    CHECK_NEAR(lob->bids[NEXUS_MAX_LEVELS_PER_SIDE - 1].price, 0.07, 1e-9);

    /* Quantization: 100.011 and 100.010 are the same cent level. */
    memset(&g_lob, 0, sizeof(g_lob));
    ev = make_ev(NEXUS_SIDE_BUY, 100.011, 50.0);
    nexus_lob_update(lob, &ev);
    ev = make_ev(NEXUS_SIDE_BUY, 100.010, 25.0);
    nexus_lob_update(lob, &ev);
    CHECK(nexus_lob_bid_levels(lob) == 1);
    CHECK_NEAR(lob->bids[0].total_volume, 75.0, 1e-12);
}

int main(void) {
    test_rolling_mean();
    test_rolling_std_and_zscore();
    test_order_book_imbalance();
    test_cumulative_delta();
    test_delta_imbalance();
    test_kyle_lambda();
    test_effective_spread_bps();
    test_vpin();
    test_intraday_volume_profile();
    test_rvol();
    test_aggregate_ticks_to_bars();
    test_parkinson();
    test_garman_klass();

    test_risk_flat_deadline();
    test_risk_consecutive_losses_halt();
    test_risk_max_trades_per_day();
    test_risk_concentration_limit();
    test_risk_daily_loss_halt();
    test_risk_missing_price_rejected();
    test_risk_trade_counters_reset_on_new_day();
    test_risk_market_order_with_reference_price();
    test_risk_tz_offset_shifts_flat_deadline();
    test_risk_record_order_filled_limit();
    test_risk_covering_short_counts_as_reducing();

    test_validation();
    test_black_scholes();
    test_lob();

    if (g_failures > 0) {
        fprintf(stderr, "%d of %d checks FAILED\n", g_failures, g_checks);
        return 1;
    }
    printf("[OK] all C core tests passed (%d assertions)\n", g_checks);
    return 0;
}
