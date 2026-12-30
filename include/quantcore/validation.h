/* Research validation metrics (port of python/quantcore/research/validation.py). */
#ifndef QUANTCORE_VALIDATION_H
#define QUANTCORE_VALIDATION_H

#include <stdbool.h>
#include <stddef.h>

typedef struct {
    double observed_sr;
    double expected_max_sr_noise;
    double dsr_probability;
    bool is_significant;
    int trials_penalized;
    int variance_denominator_T;
    bool legacy_fallback;
} qc_dsr_result_t;

/* Deflated Sharpe Ratio (Lo 2002 variance, Bailey/Lopez de Prado multiple-test
 * correction).
 *
 * num_observations: pass -1 when unknown, to fall back to annualization_factor
 * (matches the Python signature with num_observations=None).
 * Returns 0 on success, -1 for invalid arguments (num_trials < 1,
 * num_observations in [0, 2), or NULL out).
 */
int qc_deflated_sharpe_ratio(double observed_sr, int num_trials, double skewness, double kurtosis,
                             int annualization_factor, int num_observations, qc_dsr_result_t *out);

typedef struct {
    int lag;
    double correlation;
} qc_decay_point_t;

/* Pearson correlation of signal(t) with returns(t+lag), NaNs skipped.
 * Writes up to min(max_lag, n-1, out_cap) points and returns the count. */
size_t qc_signal_decay(const double *returns, const double *signal, size_t n, int max_lag,
                       qc_decay_point_t *out, size_t out_cap);

#endif /* QUANTCORE_VALIDATION_H */
