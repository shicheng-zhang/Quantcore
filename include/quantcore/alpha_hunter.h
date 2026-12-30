/* Alpha Hunter lead-lag scan (port of python/quantcore/research/alpha_hunter.py).
 *
 * Input: clean price matrix (n_days rows, n_assets columns, row-major, no
 * NaNs). The scan uses pct_change with the first row set to 0, demeaned
 * Pearson correlation at every lag in [-max_lag, max_lag], keeps the largest
 * absolute correlation per ordered pair, and reports pairs with |corr| > 0.3.
 * Indices are returned; the caller maps them to symbols.
 */
#ifndef QUANTCORE_ALPHA_HUNTER_H
#define QUANTCORE_ALPHA_HUNTER_H

#include <stddef.h>

typedef struct {
    int source;          /* asset index */
    int target;          /* asset index */
    int lag_hours;       /* lag in bars: positive means source leads target */
    double correlation;  /* rounded to 3 decimals, as in the Python API */
    double strength;     /* |correlation|, rounded to 3 decimals */
} qc_lead_lag_t;

/* Writes up to out_cap results (at most n_assets*(n_assets-1)) and returns
 * the number written. Returns 0 for invalid arguments. */
size_t qc_lead_lag_matrix(const double *prices, size_t n_days, size_t n_assets, int max_lag,
                          qc_lead_lag_t *out, size_t out_cap);

#endif /* QUANTCORE_ALPHA_HUNTER_H */
