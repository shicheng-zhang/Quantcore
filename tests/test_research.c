/* Tests for the C research math: backtester, HRP, StatArb, alpha hunter.
 *
 * Golden values were recorded from the Python implementation on the same
 * deterministic inputs (see C_CONVERSION_PLAN.md progress log). HRP weights are
 * checked in the original asset order, which fixes the Python positional
 * relabeling bug described in portfolio.h.
 */
#include "quantcore/alpha_hunter.h"
#include "quantcore/backtester.h"
#include "quantcore/portfolio.h"
#include "quantcore/stat_arb.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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

static double bt_price(int i, int j) {
    return 100.0 + 10.0 * j + 0.5 * i + 3.0 * sin(i * 0.3 * (j + 1)) + 0.05 * i * j;
}

static double hrp_price(int i, int j) {
    return 100.0 + 10.0 * j + 0.4 * i + 2.5 * sin(i * 0.25 * (j + 1)) + 0.02 * i * j;
}

static void test_backtester(void) {
    const size_t nd = 80, na = 4;
    double prices[80 * 4];
    for (size_t i = 0; i < nd; ++i) {
        for (size_t j = 0; j < na; ++j) prices[i * na + j] = bt_price((int)i, (int)j);
    }
    double equity[80], drawdown[80];
    qc_backtest_metrics_t m;

    CHECK(qc_backtest_cross_sectional_momentum(prices, nd, na, 20, 5.0, equity, drawdown, &m) == 0);
    CHECK_NEAR(m.total_return, -0.7641461494453749, 1e-9);
    CHECK_NEAR(m.cagr, -0.9894360738021076, 1e-9);
    CHECK_NEAR(m.sharpe, -44.711139139397396, 1e-9);
    CHECK_NEAR(m.max_dd, -0.7641461494453749, 1e-8);
    CHECK_NEAR(m.avg_daily_turnover, 1.0166666666666666, 1e-9);
    CHECK_NEAR(equity[0], 1.0, 1e-12);
    CHECK_NEAR(equity[20], 0.9995, 1e-12);
    CHECK_NEAR(equity[79], 0.23585385055462516, 1e-9);
    CHECK_NEAR(drawdown[19], 0.0, 1e-12);
    CHECK_NEAR(drawdown[79], -0.7641461494453748, 1e-8);

    /* Short window (n_days < 30): CAGR equals raw return; outputs may be NULL. */
    const size_t nd2 = 25, na2 = 3;
    double prices2[25 * 3];
    for (size_t i = 0; i < nd2; ++i) {
        for (size_t j = 0; j < na2; ++j) prices2[i * na2 + j] = bt_price((int)i, (int)j);
    }
    double equity2[25];
    CHECK(qc_backtest_cross_sectional_momentum(prices2, nd2, na2, 10, 10.0, equity2, NULL, &m) == 0);
    CHECK_NEAR(m.total_return, -0.054572208055324145, 1e-9);
    CHECK_NEAR(m.cagr, -0.054572208055324145, 1e-9);
    CHECK_NEAR(m.sharpe, -3.743414448115465, 1e-9);
    CHECK_NEAR(m.max_dd, -0.062633174448675595, 1e-9);
    CHECK_NEAR(m.avg_daily_turnover, 0.6666666666666666, 1e-12);
    CHECK_NEAR(equity2[0], 1.0, 1e-12);
    CHECK_NEAR(equity2[24], 0.9454277919446759, 1e-9);

    /* Invalid arguments. */
    CHECK(qc_backtest_cross_sectional_momentum(prices2, nd2, 1, 10, 5.0, NULL, NULL, &m) == -1);
    CHECK(qc_backtest_cross_sectional_momentum(prices2, nd2, na2, 0, 5.0, NULL, NULL, &m) == -1);
    CHECK(qc_backtest_cross_sectional_momentum(prices2, 10, na2, 10, 5.0, NULL, NULL, &m) == -1);
    CHECK(qc_backtest_cross_sectional_momentum(prices2, nd2, na2, 10, 5.0, NULL, NULL, NULL) == -1);
}

static void test_hrp(void) {
    qc_hrp_result_t res;

    /* Four assets, 40 observations. Golden from Python with corrected id mapping. */
    const size_t n_obs = 40, na = 4;
    double prices[40 * 4];
    for (size_t i = 0; i < n_obs; ++i) {
        for (size_t j = 0; j < na; ++j) prices[i * na + j] = hrp_price((int)i, (int)j);
    }
    CHECK(qc_hrp_optimize(prices, n_obs, na, &res) == 0);
    CHECK(res.n_assets == 4);
    CHECK(res.clusters[0] == 0);
    CHECK(res.clusters[1] == 2);
    CHECK(res.clusters[2] == 1);
    CHECK(res.clusters[3] == 3);
    CHECK_NEAR(res.weights[0], 0.6270746833485021, 1e-9);
    CHECK_NEAR(res.weights[1], 0.19473236807099764, 1e-9);
    CHECK_NEAR(res.weights[2], 0.10544134098435286, 1e-9);
    CHECK_NEAR(res.weights[3], 0.07275160759614735, 1e-9);
    CHECK_NEAR(res.weights[0] + res.weights[1] + res.weights[2] + res.weights[3], 1.0, 1e-9);

    /* Three assets, 35 observations. */
    const size_t n_obs2 = 35, na2 = 3;
    double prices2[35 * 3];
    for (size_t i = 0; i < n_obs2; ++i) {
        for (size_t j = 0; j < na2; ++j) prices2[i * na2 + j] = hrp_price((int)i, (int)j);
    }
    CHECK(qc_hrp_optimize(prices2, n_obs2, na2, &res) == 0);
    CHECK(res.n_assets == 3);
    CHECK(res.clusters[0] == 2);
    CHECK(res.clusters[1] == 0);
    CHECK(res.clusters[2] == 1);
    CHECK_NEAR(res.weights[0], 0.6920069508493732, 1e-9);
    CHECK_NEAR(res.weights[1], 0.19316829156264093, 1e-9);
    CHECK_NEAR(res.weights[2], 0.11482475758798583, 1e-9);
    CHECK_NEAR(res.weights[0] + res.weights[1] + res.weights[2], 1.0, 1e-9);

    /* Invalid arguments. */
    CHECK(qc_hrp_optimize(prices, n_obs, 1, &res) == -1);
    CHECK(qc_hrp_optimize(prices, 2, na, &res) == -1);
    CHECK(qc_hrp_optimize(prices, n_obs, na, NULL) == -1);
}

static void test_stat_arb(void) {
    /* Golden hedge ratio / spread / half-life. */
    const size_t n = 60;
    double y[60], x[60];
    for (size_t i = 0; i < n; ++i) {
        y[i] = 100.0 + 0.5 * (double)i + 1.2 * sin(0.2 * (double)i);
        x[i] = 50.0 + 0.25 * (double)i + 0.6 * sin(0.2 * (double)i + 0.1);
    }
    qc_ols_result_t ols;
    CHECK(qc_statarb_hedge_ratio(y, x, n, &ols) == 0);
    CHECK_NEAR(ols.slope, 2.002669814684751, 1e-9);
    CHECK_NEAR(ols.intercept, -0.14791390533454774, 1e-9);

    double spread[60];
    qc_statarb_spread(y, x, n, ols.slope, ols.intercept, spread);
    CHECK_NEAR(spread[0], -0.10553685091225873, 1e-9);
    CHECK_NEAR(spread[59], -0.11443197562749674, 1e-9);
    CHECK_NEAR(qc_statarb_half_life(spread, n), 35.05684239081611, 1e-6);

    double s[80];
    for (size_t i = 0; i < 80; ++i) {
        s[i] = 3.0 * exp(-0.1 * (double)i) * cos((double)i) + 0.05 * sin(3.0 * (double)i);
    }
    CHECK_NEAR(qc_statarb_half_life(s, 80), 1.193910910164976, 1e-6);

    /* Purged CV golden pair (non-zero mean-reverting spread). */
    const size_t n2 = 200;
    double y2[200], x2[200];
    for (size_t i = 0; i < n2; ++i) {
        const double di = (double)i;
        x2[i] = 50.0 + 0.05 * di + 2.0 * sin(di * 0.1) + 0.3 * cos(di * 0.13);
        const double sp = 5.0 * sin(di * 0.1) + 1.5 * cos(di * 0.17);
        y2[i] = 2.0 * x2[i] + sp;
    }
    qc_ols_result_t ols2;
    CHECK(qc_statarb_hedge_ratio(y2, x2, n2, &ols2) == 0);
    CHECK_NEAR(ols2.slope, 2.3617507244829574, 1e-8);
    CHECK_NEAR(ols2.intercept, -19.74360176726509, 1e-7);
    double spread2[200];
    qc_statarb_spread(y2, x2, n2, ols2.slope, ols2.intercept, spread2);
    CHECK_NEAR(qc_statarb_half_life(spread2, n2), 95.41949603419205, 1e-5);
    CHECK_NEAR(qc_statarb_purged_cv(y2, x2, n2, 5, 0.05, 2.0), 1.1973108443064404, 1e-8);

    /* Too short for any split -> 0.0. */
    CHECK_NEAR(qc_statarb_purged_cv(y2, x2, 20, 5, 0.05, 2.0), 0.0, 1e-12);

    /* OLS guards. */
    double one_y[1] = {1.0}, one_x[1] = {1.0};
    CHECK(qc_ols_regression(one_x, one_y, 1, &ols) == -1);
    double const_x[5] = {2, 2, 2, 2, 2}, ys[5] = {1, 2, 3, 4, 5};
    CHECK(qc_ols_regression(const_x, ys, 5, &ols) == -1);
    CHECK_NEAR(qc_statarb_half_life(s, 5), 999.0, 1e-12);
}

static void test_alpha_hunter(void) {
    const size_t n = 60, na = 3;
    double prices[60 * 3];
    for (size_t i = 0; i < n; ++i) {
        for (size_t j = 0; j < na; ++j) {
            prices[i * na + j] = 100.0 + 5.0 * (double)j + 0.3 * (double)i +
                                 2.0 * sin((double)i * 0.35 * (double)(j + 1));
        }
    }
    /* Column 1 = column 0 shifted two hours ahead (B leads A by 2). */
    for (size_t i = 0; i < n; ++i) {
        prices[i * na + 1] = (i + 2 < n) ? prices[(i + 2) * na + 0] : prices[(n - 1) * na + 0];
    }

    qc_lead_lag_t out[8];
    const size_t count = qc_lead_lag_matrix(prices, n, na, 4, out, 8);
    CHECK(count == 2);
    CHECK(out[0].source == 0);
    CHECK(out[0].target == 1);
    CHECK(out[0].lag_hours == -2);
    CHECK_NEAR(out[0].correlation, 0.966, 1e-9);
    CHECK_NEAR(out[0].strength, 0.966, 1e-9);
    CHECK(out[1].source == 1);
    CHECK(out[1].target == 0);
    CHECK(out[1].lag_hours == 2);
    CHECK_NEAR(out[1].correlation, 0.966, 1e-9);

    /* A constant price column (zero returns) is skipped. */
    for (size_t i = 0; i < n; ++i) prices[i * na + 2] = 100.0;
    const size_t count2 = qc_lead_lag_matrix(prices, n, na, 4, out, 8);
    CHECK(count2 == 2);

    /* Output cap is respected; invalid arguments return 0. */
    CHECK(qc_lead_lag_matrix(prices, n, na, 4, out, 1) == 1);
    CHECK(qc_lead_lag_matrix(prices, n, na, -1, out, 8) == 0);
    CHECK(qc_lead_lag_matrix(prices, n, 1, 4, out, 8) == 0);
}

int main(void) {
    test_backtester();
    test_hrp();
    test_stat_arb();
    test_alpha_hunter();
    if (g_failures > 0) {
        fprintf(stderr, "%d of %d checks FAILED\n", g_failures, g_checks);
        return 1;
    }
    printf("[OK] all C research tests passed (%d assertions)\n", g_checks);
    return 0;
}
