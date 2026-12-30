/* Hierarchical Risk Parity (port of python/quantcore/portfolio/hrp.py).
 *
 * Input: clean price matrix (n_obs rows, n_assets columns, row-major, no NaNs;
 * the caller drops sparse columns before calling as the Python code does).
 * Uses single-linkage clustering on sqrt(0.5 * (1 - corr)), quasi-diagonal
 * ordering, and inverse-variance recursive bisection.
 *
 * Fix while porting: the Python code relabeled the weights Series with the
 * symbol list positionally, which swapped weights between assets whenever the
 * cluster order was not 0..n-1. Here weights are returned in the original
 * input asset order.
 */
#ifndef QUANTCORE_PORTFOLIO_H
#define QUANTCORE_PORTFOLIO_H

#include <stddef.h>

#define QC_HRP_MAX_ASSETS 64

typedef struct {
    size_t n_assets;
    double weights[QC_HRP_MAX_ASSETS]; /* indexed by input asset order */
    int clusters[QC_HRP_MAX_ASSETS];   /* leaf order (indices into input assets) */
} qc_hrp_result_t;

/* Returns 0 on success, -1 for invalid arguments (n_assets < 2 or
 * > QC_HRP_MAX_ASSETS, n_obs < 3, NULL pointers). */
int qc_hrp_optimize(const double *prices, size_t n_obs, size_t n_assets, qc_hrp_result_t *out);

#endif /* QUANTCORE_PORTFOLIO_H */
