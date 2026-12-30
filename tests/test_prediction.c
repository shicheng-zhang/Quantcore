/* Tests for the prediction suite (Phase 2). Golden values were recorded from
 * python/quantcore/research/prediction_suite.py on the same deterministic bars. */
#include "quantcore/prediction.h"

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

static void make_bars(qc_bar_t *bars, int n) {
    for (int i = 0; i < n; ++i) {
        const double di = (double)i;
        const double close = 100.0 + 0.5 * di + 3.0 * sin(di * 0.3);
        bars[i].timestamp_ns = (int64_t)i * 86400000000000LL;
        bars[i].open = close - 0.3 * sin(di * 0.7);
        bars[i].high = close + 1.0 + 0.2 * cos(di);
        bars[i].low = close - 1.0 + 0.2 * sin(di);
        bars[i].close = close;
        bars[i].volume = 1000.0 + 100.0 * (double)(i % 7) + 50.0 * sin(di * 0.5);
    }
}

static void test_indicators(void) {
    qc_bar_t bars[60];
    make_bars(bars, 60);
    qc_indicator_row_t rows[60];
    CHECK(qc_predict_indicators(bars, 60, rows) == 0);
    const qc_indicator_row_t *r = &rows[59];
    CHECK_NEAR(r->ema9, 125.82162050916182, 1e-7);
    CHECK_NEAR(r->ema21, 123.82033635271404, 1e-7);
    CHECK_NEAR(r->ema50, 118.18510060034696, 1e-7);
    CHECK_NEAR(r->macd, 2.684813023250399, 1e-7);
    CHECK_NEAR(r->macd_signal, 3.15742287822119, 1e-7);
    CHECK_NEAR(r->macd_hist, -0.4726098549707909, 1e-7);
    CHECK_NEAR(r->rsi, 81.20041055173719, 1e-7);
    CHECK_NEAR(r->atr, 2.037701637344491, 1e-7);
    CHECK_NEAR(r->bb_upper, 129.8687632905721, 1e-7);
    CHECK_NEAR(r->bb_lower, 119.84555751062474, 1e-7);
    CHECK_NEAR(r->bb_width, 0.08027738055060975, 1e-7);
    CHECK_NEAR(r->bb_pct_b, 0.6900681570201217, 1e-7);
    CHECK_NEAR(r->kc_upper, 126.87688880873077, 1e-7);
    CHECK_NEAR(r->kc_lower, 120.7637838966973, 1e-7);
    CHECK_NEAR(r->vwap, 114.85799867276934, 1e-7);
    CHECK_NEAR(r->vwap_std, 1.7482072520480174, 1e-7);
    CHECK(r->ttm_squeeze == 0);
    /* Early rows must not report a squeeze while Bollinger bands are NaN. */
    CHECK(rows[0].ttm_squeeze == 0);
    CHECK(isnan(rows[0].rsi));

    CHECK(qc_predict_indicators(NULL, 0, NULL) == 0);
    CHECK(qc_predict_indicators(NULL, 3, rows) == -1);
}

static void test_hurst_ou_profile(void) {
    double prices[60], volumes[60];
    for (int i = 0; i < 60; ++i) {
        prices[i] = 100.0 + 0.5 * (double)i + 3.0 * sin((double)i * 0.3);
        volumes[i] = 1000.0 + 100.0 * (double)(i % 7) + 50.0 * sin((double)i * 0.5);
    }
    CHECK_NEAR(qc_estimate_hurst(prices, 60, 20), 0.17315440901877485, 1e-9);
    CHECK_NEAR(qc_estimate_hurst(prices, 10, 20), 0.50, 1e-12);

    double theta = 0, mu = 0, sigma = 0;
    CHECK(qc_estimate_ou(prices, 60, &theta, &mu, &sigma) == 0);
    CHECK_NEAR(theta, 0.012265499260635105, 1e-9);
    CHECK_NEAR(mu, 151.60421315485587, 1e-7);
    CHECK_NEAR(sigma, 0.6169662375118724, 1e-8);
    /* Short series fallback: theta 0.05, mu = mean, sigma 0.01. */
    CHECK(qc_estimate_ou(prices, 10, &theta, &mu, &sigma) == 0);
    CHECK_NEAR(theta, 0.05, 1e-12);
    CHECK_NEAR(sigma, 0.01, 1e-12);
    CHECK(qc_estimate_ou(prices, 1, &theta, &mu, &sigma) == -1);

    qc_volume_profile_t vp;
    CHECK(qc_predict_volume_profile(prices, volumes, 60, 20, &vp) == 0);
    CHECK_NEAR(vp.poc, 126.36, 0.006);
    CHECK_NEAR(vp.vah, 126.36, 0.006);
    CHECK_NEAR(vp.val, 106.08, 0.006);
    CHECK(vp.n_levels == 20);
    int pocs = 0, in_va = 0;
    for (size_t i = 0; i < vp.n_levels; ++i) {
        if (vp.levels[i].is_poc) ++pocs;
        if (vp.levels[i].in_value_area) ++in_va;
        if (vp.levels[i].is_poc) CHECK(vp.levels[i].in_value_area);
    }
    CHECK(pocs == 1);
    CHECK(in_va > 0 && in_va <= 20);

    /* Flat prices: POC/VAH/VAL all equal the single price. */
    double flat[5] = {42, 42, 42, 42, 42};
    double flat_v[5] = {1, 1, 1, 1, 1};
    CHECK(qc_predict_volume_profile(flat, flat_v, 5, 24, &vp) == 0);
    CHECK_NEAR(vp.poc, 42.0, 1e-12);
    CHECK_NEAR(vp.vah, 42.0, 1e-12);
    CHECK_NEAR(vp.val, 42.0, 1e-12);
    CHECK(vp.n_levels == 0);
    CHECK(qc_predict_volume_profile(prices, volumes, 60, 0, &vp) == -1);
    CHECK(qc_predict_volume_profile(prices, volumes, 60, 65, &vp) == -1);
}

static void test_probabilities_and_simulation(void) {
    CHECK_NEAR(qc_barrier_hit_prob(100, 110, 0.1, 0.05, 0.25), 0.23454991722587695, 1e-10);
    CHECK_NEAR(qc_barrier_hit_prob(100, 90, 0.1, 0.05, 0.25), 0.17691176375995454, 1e-10);
    CHECK_NEAR(qc_terminal_prob(100, 110, 0.1, 0.05, 0.25), 0.11862826124675291, 1e-10);
    CHECK_NEAR(qc_terminal_prob(100, 90, 0.1, 0.05, 0.25), 0.08748057630792266, 1e-10);
    CHECK_NEAR(qc_barrier_hit_prob(100, 110, 0.1, 0.05, 0.0), 0.0, 1e-12);
    CHECK(qc_barrier_hit_prob(100, 110, 0.1, 0.05, 0.25) >
          qc_terminal_prob(100, 110, 0.1, 0.05, 0.25));

    const int paths = 100, steps = 10;
    double *a = malloc((size_t)paths * (steps + 1) * sizeof(double));
    double *b = malloc((size_t)paths * (steps + 1) * sizeof(double));
    CHECK(a != NULL && b != NULL);
    if (a && b) {
        qc_sim_jump_diffusion(100.0, 0.05, steps, 0.05, 0.25, paths, 100.0, 0.1, 7, a);
        qc_sim_jump_diffusion(100.0, 0.05, steps, 0.05, 0.25, paths, 100.0, 0.1, 7, b);
        CHECK(memcmp(a, b, (size_t)paths * (steps + 1) * sizeof(double)) == 0);
        int ok = 1;
        for (int p = 0; p < paths; ++p) {
            if (a[(size_t)p * (steps + 1)] != 100.0) ok = 0;
            for (int t = 1; t <= steps; ++t) {
                const double v = a[(size_t)p * (steps + 1) + t];
                if (!(v >= 5.0) || !isfinite(v)) ok = 0;
            }
        }
        CHECK(ok);
        qc_sim_jump_diffusion(100.0, 0.05, steps, 0.05, 0.25, paths, 100.0, 0.1, 8, b);
        CHECK(memcmp(a, b, (size_t)paths * (steps + 1) * sizeof(double)) != 0);
    }
    free(a);
    free(b);
}

static void test_analyze_and_predict(void) {
    qc_bar_t bars[60];
    make_bars(bars, 60);
    qc_prediction_t p;
    CHECK(qc_analyze_and_predict(bars, 60, 5, 200, &p) == 0);
    CHECK_NEAR(p.current_price, 126.76, 1e-9);
    CHECK(strcmp(p.regime, "MEAN_REVERTING") == 0);
    CHECK(strcmp(p.bias, "OVERBOUGHT_REVERSAL") == 0);
    CHECK(strcmp(p.action, "SHORT") == 0);
    CHECK_NEAR(p.hurst, 0.173, 1e-9);
    CHECK_NEAR(p.annualized_volatility_pct, 8.1, 1e-9);
    CHECK_NEAR(p.atr, 2.04, 1e-9);
    CHECK_NEAR(p.mean_reversion_gravity, 141.51, 1e-9);
    CHECK_NEAR(p.resistance_2, 130.84, 1e-9);
    CHECK_NEAR(p.resistance_1, 128.80, 1e-9);
    CHECK_NEAR(p.poc, 126.36, 0.006);
    CHECK_NEAR(p.vah, 126.36, 0.006);
    CHECK_NEAR(p.val, 106.08, 0.006);
    CHECK_NEAR(p.support_1, 124.72, 1e-9);
    CHECK_NEAR(p.support_2, 122.69, 1e-9);
    CHECK_NEAR(p.vwap, 114.86, 1e-9);

    const double base_golden[6] = {126.76, 126.79, 126.81, 126.83, 126.85, 126.87};
    const double ou_golden[6] = {126.76, 126.76, 126.76, 126.76, 126.77, 126.77};
    const double mom_golden[6] = {126.76, 126.88, 127.00, 127.10, 127.20, 127.29};
    const double pct_golden[6] = {0.0, 0.02, 0.04, 0.05, 0.07, 0.08};
    for (int s = 0; s <= 5; ++s) {
        CHECK_NEAR(p.base_path[s], base_golden[s], 0.006);
        CHECK_NEAR(p.ou_path[s], ou_golden[s], 0.006);
        CHECK_NEAR(p.momentum_path[s], mom_golden[s], 0.006);
    }
    for (int s = 1; s <= 5; ++s) {
        CHECK_NEAR(p.forecast_expected[s], base_golden[s], 1e-9);
        CHECK_NEAR(p.forecast_pct[s], pct_golden[s], 1e-9);
    }

    /* Simulation-dependent fields: invariants, not golden values. */
    CHECK(p.horizon_steps == 5);
    CHECK(p.conviction >= 45 && p.conviction <= 95);
    CHECK_NEAR(p.bull_prob_pct + p.base_prob_pct + p.bear_prob_pct, 100.0, 0.15);
    CHECK(p.bull_prob_pct >= 0 && p.base_prob_pct >= 0 && p.bear_prob_pct >= 0);
    CHECK(p.bull_target >= p.base_target && p.base_target >= p.bear_target);
    for (int s = 0; s <= 5; ++s) {
        CHECK(p.cone_p5[s] <= p.cone_p25[s]);
        CHECK(p.cone_p25[s] <= p.cone_p50[s]);
        CHECK(p.cone_p50[s] <= p.cone_p75[s]);
        CHECK(p.cone_p75[s] <= p.cone_p95[s]);
    }
    CHECK(strcmp(p.action, "SHORT") == 0);
    CHECK_NEAR(p.stop_loss, 129.82, 1e-9);
    CHECK_NEAR(p.target_1, 123.71, 1e-9);
    CHECK_NEAR(p.target_2, 120.65, 1e-9);
    CHECK_NEAR(p.rr_ratio, 1.0, 1e-9);

    CHECK_NEAR(p.tech_rsi, 81.2, 1e-9);
    CHECK_NEAR(p.tech_macd_hist, -0.473, 1e-9);
    CHECK(p.tech_ttm_squeeze == 0);
    CHECK_NEAR(p.tech_ema9, 125.82, 1e-9);
    CHECK_NEAR(p.tech_ema21, 123.82, 1e-9);
    CHECK_NEAR(p.tech_ema50, 118.19, 1e-9);
    CHECK_NEAR(p.tech_bb_upper, 129.87, 1e-9);
    CHECK_NEAR(p.tech_bb_lower, 119.85, 1e-9);

    /* Guards. */
    CHECK(qc_analyze_and_predict(bars, 19, 5, 100, &p) == -1);
    CHECK(qc_analyze_and_predict(bars, 60, 0, 100, &p) == -1);
    CHECK(qc_analyze_and_predict(bars, 60, QC_PRED_MAX_HORIZON + 1, 100, &p) == -1);
    CHECK(qc_analyze_and_predict(bars, 60, 5, 0, &p) == -1);
    CHECK(qc_analyze_and_predict(NULL, 60, 5, 100, &p) == -1);
}

static void test_reviewer(void) {
    qc_bar_t bars[140];
    make_bars(bars, 140);
    qc_review_t r;
    CHECK(qc_review_predictions(bars, 140, 50, 5, &r) == 0);
    CHECK(r.total_evaluations == 50);
    CHECK_NEAR(r.directional_hit_rate_pct, 68.0, 1e-9);
    CHECK_NEAR(r.mae, 3.32, 1e-9);
    CHECK_NEAR(r.rmse, 3.80, 1e-9);
    CHECK_NEAR(r.mape_pct, 2.10, 1e-9);
    CHECK(strcmp(r.model_grade, "A (Institutional Alpha)") == 0);
    CHECK(strcmp(r.quality_status, "EXCELLENT") == 0);
    CHECK_NEAR(r.strategy_cumulative_return_pct, 102.27, 1e-9);
    CHECK_NEAR(r.buy_and_hold_return_pct, 17.36, 1e-9);
    CHECK_NEAR(r.alpha_over_benchmark_pct, 84.91, 1e-9);
    CHECK(r.equity_points == 51);
    CHECK_NEAR(r.final_equity, 20227.32, 1e-9);

    CHECK(r.n_samples == 10);
    const qc_review_eval_t *last = &r.samples[9];
    CHECK(last->bar_index == 134);
    CHECK_NEAR(last->anchor_price, 168.79, 1e-9);
    CHECK_NEAR(last->predicted_price, 171.20, 1e-9);
    CHECK_NEAR(last->actual_price, 167.23, 1e-9);
    CHECK(last->predicted_up == 1);
    CHECK(last->actual_up == 0);
    CHECK(last->hit == 0);
    CHECK_NEAR(last->abs_error, 3.97, 1e-9);
    CHECK_NEAR(last->pct_error, 2.38, 1e-9);

    CHECK(r.n_overlays == 5);
    const qc_review_overlay_t *ov = &r.overlays[0];
    CHECK(ov->anchor_idx == 85);
    CHECK(strcmp(ov->regime_at_time, "TRENDING_BULL") == 0);
    CHECK(ov->hit == 1);
    const double pp[6] = {143.58, 143.87, 144.13, 144.38, 144.61, 144.82};
    const double ap[6] = {143.58, 144.86, 145.97, 146.86, 147.50, 147.87};
    for (int s = 0; s <= 5; ++s) {
        CHECK_NEAR(ov->predicted_path[s], pp[s], 1e-9);
        CHECK_NEAR(ov->actual_path[s], ap[s], 1e-9);
    }

    qc_bar_t small[74];
    make_bars(small, 74);
    CHECK(qc_review_predictions(small, 74, 50, 5, &r) == -1);
    CHECK(qc_review_predictions(bars, 140, 50, 0, &r) == -1);
}

int main(void) {
    test_indicators();
    test_hurst_ou_profile();
    test_probabilities_and_simulation();
    test_analyze_and_predict();
    test_reviewer();
    if (g_failures > 0) {
        fprintf(stderr, "%d of %d checks FAILED\n", g_failures, g_checks);
        return 1;
    }
    printf("[OK] all C prediction tests passed (%d assertions)\n", g_checks);
    return 0;
}
