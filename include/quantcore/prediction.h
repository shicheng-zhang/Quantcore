/* Advanced prediction suite (port of python/quantcore/research/prediction_suite.py).
 *
 * Contains the deterministic technical core: indicators, Hurst exponent,
 * Ornstein-Uhlenbeck fit, volume profile, closed-form barrier / terminal
 * probabilities, jump-diffusion Monte Carlo, the ensemble forecast
 * (analyze_and_predict) and the walk-forward reviewer.
 *
 * The Monte Carlo paths use a self-contained deterministic RNG, so the C
 * simulation is repeatable but does not reproduce numpy's bit stream. Fields
 * that depend on the simulation (cone percentiles, scenario probabilities,
 * conviction) are covered by range and monotonicity tests, not golden values.
 */
#ifndef QUANTCORE_PREDICTION_H
#define QUANTCORE_PREDICTION_H

#include "types.h"
#include <stddef.h>
#include <stdint.h>

#define QC_PRED_MAX_HORIZON 16
#define QC_PRED_MAX_EVALS 512
#define QC_PRED_MAX_OVERLAYS 5

typedef struct {
    double ema9, ema21, ema50;
    double macd, macd_signal, macd_hist;
    double rsi;
    double atr;
    double bb_upper, bb_lower, bb_width, bb_pct_b;
    double kc_upper, kc_lower;
    int ttm_squeeze;
    double vwap;
    double vwap_std;
} qc_indicator_row_t;

typedef struct {
    double current_price;
    char regime[24];
    char regime_description[128];
    char bias[24];
    char action[24];
    int conviction;
    double hurst;
    double annualized_volatility_pct;
    double atr;
    double mean_reversion_gravity;
    qc_volume_profile_t vprofile;
    double resistance_2, resistance_1, poc, vah, val, support_1, support_2, vwap;
    double bull_target, bull_move_pct, bull_prob_pct;
    double base_target, base_move_pct, base_prob_pct;
    double bear_target, bear_move_pct, bear_prob_pct;
    double entry_low, entry_high, stop_loss, target_1, target_2, rr_ratio;
    int horizon_steps;
    double forecast_expected[QC_PRED_MAX_HORIZON + 1];
    double forecast_pct[QC_PRED_MAX_HORIZON + 1];
    double cone_p5[QC_PRED_MAX_HORIZON + 1];
    double cone_p25[QC_PRED_MAX_HORIZON + 1];
    double cone_p50[QC_PRED_MAX_HORIZON + 1];
    double cone_p75[QC_PRED_MAX_HORIZON + 1];
    double cone_p95[QC_PRED_MAX_HORIZON + 1];
    double base_path[QC_PRED_MAX_HORIZON + 1];
    double ou_path[QC_PRED_MAX_HORIZON + 1];
    double momentum_path[QC_PRED_MAX_HORIZON + 1];
    double tech_rsi, tech_macd_hist, tech_ema9, tech_ema21, tech_ema50;
    double tech_bb_upper, tech_bb_lower;
    int tech_ttm_squeeze;
} qc_prediction_t;

typedef struct {
    int bar_index;
    double anchor_price, predicted_price, actual_price;
    int predicted_up, actual_up, hit;
    double abs_error, pct_error;
} qc_review_eval_t;

typedef struct {
    int anchor_idx;
    int horizon;
    double anchor_price;
    double predicted_path[QC_PRED_MAX_HORIZON + 1];
    double actual_path[QC_PRED_MAX_HORIZON + 1];
    char regime_at_time[24];
    int hit;
} qc_review_overlay_t;

typedef struct {
    int total_evaluations;
    double directional_hit_rate_pct;
    double mae, rmse, mape_pct;
    char model_grade[48];
    char quality_status[24];
    double strategy_cumulative_return_pct;
    double buy_and_hold_return_pct;
    double alpha_over_benchmark_pct;
    int equity_points;
    double final_equity;
    qc_review_eval_t samples[10];
    int n_samples;
    qc_review_overlay_t overlays[QC_PRED_MAX_OVERLAYS];
    int n_overlays;
} qc_review_t;

/* Computes the indicator row for every bar (out has n entries). */
int qc_predict_indicators(const qc_bar_t *bars, size_t n, qc_indicator_row_t *out);

/* Hurst exponent (returns 0.50 when there is not enough data). */
double qc_estimate_hurst(const double *prices, size_t n, int max_lags);

/* OLS fit of dP = theta * (mu - P) dt + sigma dW. Returns 0, or -1 if n < 2. */
int qc_estimate_ou(const double *prices, size_t n, double *theta, double *mu, double *sigma);

/* Volume profile with `bins` price buckets (<= QC_MAX_VP_BINS). */
int qc_predict_volume_profile(const double *prices, const double *volumes, size_t n, int bins,
                              qc_volume_profile_t *out);

/* Closed-form GBM first-passage and terminal probabilities. */
double qc_barrier_hit_prob(double s0, double barrier, double t, double mu, double sigma);
double qc_terminal_prob(double s0, double barrier, double t, double mu, double sigma);

/* Simulates num_paths jump-diffusion paths. out has num_paths * (steps + 1)
 * doubles in row-major order. */
void qc_sim_jump_diffusion(double s0, double t_years, int steps, double mu, double sigma,
                           int num_paths, double gravity_target, double theta, uint64_t seed,
                           double *out);

/* Ensemble forecast. Needs at least 20 bars; horizon 1..QC_PRED_MAX_HORIZON. */
int qc_analyze_and_predict(const qc_bar_t *bars, size_t n, int horizon_steps,
                           int num_simulations, qc_prediction_t *out);

/* Walk-forward prediction audit. Needs n >= walk_forward_bars + 25. */
int qc_review_predictions(const qc_bar_t *bars, size_t n, int walk_forward_bars,
                          int forecast_horizon, qc_review_t *out);

#endif /* QUANTCORE_PREDICTION_H */
