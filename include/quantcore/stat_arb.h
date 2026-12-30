/* Statistical arbitrage core (port of python/quantcore/research/stat_arb.py).
 *
 * OLS hedge ratio, spread y - beta*x - alpha, OU half-life, and purged
 * cross-validation with embargo. The Engle-Granger cointegration p-value needs
 * statsmodels' distribution tables; it is not part of the C core and is
 * reported as unavailable until a C cointegration test replaces it.
 */
#ifndef QUANTCORE_STAT_ARB_H
#define QUANTCORE_STAT_ARB_H

#include <stddef.h>

typedef struct {
    double slope;
    double intercept;
} qc_ols_result_t;

/* OLS y = slope*x + intercept. Returns 0 on success, -1 if x has zero
 * variance or n < 2. */
int qc_ols_regression(const double *x, const double *y, size_t n, qc_ols_result_t *out);

/* Returns (beta, alpha) from y = beta*x + alpha. Alias of qc_ols_regression
 * with (x, y) order matching the Python calc_hedge_ratio(y, x). */
int qc_statarb_hedge_ratio(const double *y, const double *x, size_t n, qc_ols_result_t *out);

/* OU half-life from d(spread) on lagged spread (lag applied exactly as in
 * Python). Returns 999.0 for short series (< 10) or non-mean-reverting slope. */
double qc_statarb_half_life(const double *spread, size_t n);

/* out[i] = y[i] - beta*x[i] - alpha. Caller provides out of length n. */
void qc_statarb_spread(const double *y, const double *x, size_t n, double beta, double alpha,
                       double *out);

/* Purged cross-validation OOS Sharpe (annualized, sqrt(252)), matching
 * StatArbCrucible.purged_cross_validation. Returns 0.0 when no fold qualifies
 * or inputs are invalid. */
double qc_statarb_purged_cv(const double *y, const double *x, size_t n, int n_splits,
                            double embargo_pct, double z_entry);

#endif /* QUANTCORE_STAT_ARB_H */
