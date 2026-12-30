/* Feature engine: pure math over arrays (port of cpp/src/feature_engine.cpp).
 *
 * Output-buffer functions write exactly `n` values (NaN where the C++ version
 * returns NaN) and do not allocate. `n` must match the shorter input when two
 * arrays are passed (the C++ version used min(len_a, len_b)).
 */
#ifndef QUANTCORE_FEATURE_ENGINE_H
#define QUANTCORE_FEATURE_ENGINE_H

#include "types.h"

void qc_rolling_mean(const double *data, size_t n, int window, double *out);
void qc_rolling_std(const double *data, size_t n, int window, double *out);
void qc_rolling_zscore(const double *data, size_t n, int window, double *out);

void qc_order_book_imbalance(const double *bid_vols, const double *ask_vols, size_t n, double *out);
void qc_queue_imbalance(const double *bid_sizes, const double *ask_sizes, size_t n, double *out);
void qc_cumulative_delta(const double *signed_volumes, size_t n, double *out);
void qc_delta_imbalance(const double *buy_vols, const double *sell_vols, size_t n, double *out);
void qc_kyle_lambda(const double *price_changes, const double *signed_volumes, size_t n, int window, double *out);
void qc_effective_spread_bps(const double *prices, const double *mids, size_t n, double *out);
double qc_vpin(const double *buy_volumes, const double *sell_volumes, size_t n, int buckets);

/* Returns 0 on success (out zeroed when input is empty or flat), -1 when
 * bins is outside [1, QC_MAX_VP_BINS]. */
int qc_intraday_volume_profile(const double *prices, const double *volumes, size_t n, int bins,
                               qc_volume_profile_t *out);

void qc_rvol(const double *today_volumes, const double *avg_volumes_at_time, size_t n, double *out);

/* Returns the number of bars written, 0 for empty input or bad interval, or
 * (size_t)-1 when out_cap is too small. */
size_t qc_aggregate_ticks_to_bars(const qc_tick_t *ticks, size_t n, int64_t bar_interval_ns,
                                  qc_bar_t *out, size_t out_cap);

double qc_parkinson_volatility(const double *highs, const double *lows, size_t n, int window);
double qc_garman_klass_volatility(const double *opens, const double *highs, const double *lows,
                                  const double *closes, size_t n, int window);

#endif /* QUANTCORE_FEATURE_ENGINE_H */
