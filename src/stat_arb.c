#include "quantcore/stat_arb.h"

#include <math.h>
#include <stdlib.h>

int qc_ols_regression(const double *x, const double *y, size_t n, qc_ols_result_t *out) {
    if (x == NULL || y == NULL || out == NULL || n < 2) return -1;
    double mean_x = 0.0, mean_y = 0.0;
    for (size_t i = 0; i < n; ++i) {
        mean_x += x[i];
        mean_y += y[i];
    }
    mean_x /= (double)n;
    mean_y /= (double)n;
    double sxx = 0.0, sxy = 0.0;
    for (size_t i = 0; i < n; ++i) {
        const double dx = x[i] - mean_x;
        sxx += dx * dx;
        sxy += dx * (y[i] - mean_y);
    }
    if (!(sxx > 1e-12)) return -1;
    out->slope = sxy / sxx;
    out->intercept = mean_y - out->slope * mean_x;
    return 0;
}

int qc_statarb_hedge_ratio(const double *y, const double *x, size_t n, qc_ols_result_t *out) {
    return qc_ols_regression(x, y, n, out);
}

double qc_statarb_half_life(const double *spread, size_t n) {
    /* Python: lag = shift(1).dropna().iloc[1:], ret = diff().dropna().iloc[1:]
     * => pairs (spread[t], spread[t+1]-spread[t]) for t = 1 .. n-2. */
    if (spread == NULL || n < 12) return 999.0;
    const size_t len = n - 2;
    if (len < 10) return 999.0;
    double mean_lag = 0.0, mean_ret = 0.0;
    for (size_t i = 0; i < len; ++i) {
        const double lag = spread[i + 1];
        const double ret = spread[i + 2] - spread[i + 1];
        mean_lag += lag;
        mean_ret += ret;
    }
    mean_lag /= (double)len;
    mean_ret /= (double)len;
    double sxx = 0.0, sxy = 0.0;
    for (size_t i = 0; i < len; ++i) {
        const double dx = spread[i + 1] - mean_lag;
        const double dy = (spread[i + 2] - spread[i + 1]) - mean_ret;
        sxx += dx * dx;
        sxy += dx * dy;
    }
    if (!(sxx > 1e-12)) return 999.0;
    const double slope = sxy / sxx;
    if (!(slope < 0.0)) return 999.0;
    double hl = -log(2.0) / slope;
    if (hl < 1.0) hl = 1.0;
    if (hl > 999.0) hl = 999.0;
    return hl;
}

void qc_statarb_spread(const double *y, const double *x, size_t n, double beta, double alpha,
                       double *out) {
    for (size_t i = 0; i < n; ++i) out[i] = y[i] - beta * x[i] - alpha;
}

double qc_statarb_purged_cv(const double *y, const double *x, size_t n, int n_splits,
                            double embargo_pct, double z_entry) {
    if (y == NULL || x == NULL || n_splits < 1) return 0.0;
    if (n < (size_t)n_splits * 10) return 0.0;

    const size_t fold_size = n / (size_t)n_splits;
    double *train_y = malloc(n * sizeof(double));
    double *train_x = malloc(n * sizeof(double));
    double *spread_train = malloc(n * sizeof(double));
    double *spread_test = malloc(n * sizeof(double));
    double *strat_ret = malloc(n * sizeof(double));
    if (train_y == NULL || train_x == NULL || spread_train == NULL || spread_test == NULL ||
        strat_ret == NULL) {
        free(train_y);
        free(train_x);
        free(spread_train);
        free(spread_test);
        free(strat_ret);
        return 0.0;
    }

    double sum_sharpes = 0.0;
    size_t n_sharpes = 0;
    for (int i = 0; i < n_splits; ++i) {
        const size_t test_start = (size_t)i * fold_size;
        const size_t test_end = (i < n_splits - 1) ? ((size_t)(i + 1) * fold_size) : n;
        const size_t embargo = (size_t)((double)fold_size * embargo_pct);
        const size_t prefix_end = test_start > embargo ? test_start - embargo : 0;
        const size_t suffix_start = (test_end + embargo < n) ? test_end + embargo : n;

        size_t train_len = 0;
        for (size_t t = 0; t < prefix_end; ++t) {
            train_y[train_len] = y[t];
            train_x[train_len] = x[t];
            ++train_len;
        }
        for (size_t t = suffix_start; t < n; ++t) {
            train_y[train_len] = y[t];
            train_x[train_len] = x[t];
            ++train_len;
        }
        if (train_len < 50) continue;

        qc_ols_result_t ols;
        if (qc_statarb_hedge_ratio(train_y, train_x, train_len, &ols) != 0) continue;
        const double beta = ols.slope;
        const double alpha = ols.intercept;

        double mean_spread = 0.0;
        for (size_t t = 0; t < train_len; ++t) {
            spread_train[t] = train_y[t] - beta * train_x[t] - alpha;
            mean_spread += spread_train[t];
        }
        mean_spread /= (double)train_len;
        double ss = 0.0;
        for (size_t t = 0; t < train_len; ++t) {
            const double d = spread_train[t] - mean_spread;
            ss += d * d;
        }
        const double std_spread = train_len > 1 ? sqrt(ss / (double)(train_len - 1)) : 0.0;
        if (!(std_spread > 0.0) || !isfinite(std_spread)) continue;

        const size_t test_len = test_end - test_start;
        for (size_t t = 0; t < test_len; ++t) {
            const size_t idx = test_start + t;
            spread_test[t] = y[idx] - beta * x[idx] - alpha;
        }
        /* Signal from z-score, then shift(1) and multiply by spread change. */
        double prev_signal = 0.0;
        for (size_t t = 0; t < test_len; ++t) {
            const double z = (spread_test[t] - mean_spread) / std_spread;
            const double signal = z > z_entry ? -1.0 : (z < -z_entry ? 1.0 : 0.0);
            const double spread_ret = t == 0 ? 0.0 : spread_test[t] - spread_test[t - 1];
            double value = prev_signal * spread_ret;
            if (!isfinite(value)) value = 0.0;
            strat_ret[t] = value;
            prev_signal = signal;
        }

        if (test_len > 10) {
            double mean_s = 0.0;
            for (size_t t = 0; t < test_len; ++t) mean_s += strat_ret[t];
            mean_s /= (double)test_len;
            double var_s = 0.0;
            for (size_t t = 0; t < test_len; ++t) {
                const double d = strat_ret[t] - mean_s;
                var_s += d * d;
            }
            var_s /= (double)(test_len - 1);
            const double std_s = sqrt(var_s);
            if (std_s > 1e-12) {
                const double oos = (mean_s / std_s) * sqrt(252.0);
                if (isfinite(oos)) {
                    sum_sharpes += oos;
                    ++n_sharpes;
                }
            }
        }
    }

    free(train_y);
    free(train_x);
    free(spread_train);
    free(spread_test);
    free(strat_ret);
    return n_sharpes > 0 ? sum_sharpes / (double)n_sharpes : 0.0;
}
