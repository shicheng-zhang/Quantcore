#include "quantcore/alpha_hunter.h"

#include <math.h>
#include <stdbool.h>
#include <stdlib.h>

static double round_to(double x, double factor) {
    return round(x * factor) / factor;
}

size_t qc_lead_lag_matrix(const double *prices, size_t n_days, size_t n_assets, int max_lag,
                          qc_lead_lag_t *out, size_t out_cap) {
    if (prices == NULL || out == NULL || n_days < 2 || n_assets < 2 || max_lag < 0 ||
        out_cap == 0) {
        return 0;
    }

    const size_t n = n_days;
    double *returns = calloc(n * n_assets, sizeof(double));
    if (returns == NULL) return 0;
    for (size_t j = 0; j < n_assets; ++j) {
        returns[j] = 0.0; /* pct_change().fill_null(0) */
        for (size_t t = 1; t < n; ++t) {
            returns[t * n_assets + j] = prices[t * n_assets + j] / prices[(t - 1) * n_assets + j] - 1.0;
        }
    }

    size_t count = 0;
    for (size_t i = 0; i < n_assets && count < out_cap; ++i) {
        const double *x = returns + i; /* column i with stride n_assets */
        for (size_t j = 0; j < n_assets && count < out_cap; ++j) {
            if (i == j) continue;
            const double *y = returns + j;
            /* nanstd over a column */
            double mean_x = 0.0, mean_y = 0.0;
            for (size_t t = 0; t < n; ++t) {
                mean_x += x[t * n_assets];
                mean_y += y[t * n_assets];
            }
            mean_x /= (double)n;
            mean_y /= (double)n;
            double var_x = 0.0, var_y = 0.0;
            for (size_t t = 0; t < n; ++t) {
                const double dx = x[t * n_assets] - mean_x;
                const double dy = y[t * n_assets] - mean_y;
                var_x += dx * dx;
                var_y += dy * dy;
            }
            const double sx = sqrt(var_x / (double)n);
            const double sy = sqrt(var_y / (double)n);
            if (sx < 1e-12 || sy < 1e-12) continue;

            double best_corr = 0.0;
            int best_lag = 0;
            bool have_best = false;
            for (int lag = -max_lag; lag <= max_lag; ++lag) {
                size_t len = 0;
                size_t x_start = 0, y_start = 0;
                if (lag < 0) {
                    const size_t offset = (size_t)(-lag);
                    if (offset >= n) {
                        len = 0;
                    } else {
                        x_start = offset;
                        y_start = 0;
                        len = n - offset;
                    }
                } else if (lag > 0) {
                    if ((size_t)lag >= n) {
                        len = 0;
                    } else {
                        x_start = 0;
                        y_start = (size_t)lag;
                        len = n - (size_t)lag;
                    }
                } else {
                    x_start = 0;
                    y_start = 0;
                    len = n;
                }
                double corr = 0.0;
                if (len >= 10) {
                    double mx = 0.0, my = 0.0;
                    for (size_t t = 0; t < len; ++t) {
                        mx += x[(x_start + t) * n_assets];
                        my += y[(y_start + t) * n_assets];
                    }
                    mx /= (double)len;
                    my /= (double)len;
                    double sxx = 0.0, syy = 0.0, sxy = 0.0;
                    for (size_t t = 0; t < len; ++t) {
                        const double dx = x[(x_start + t) * n_assets] - mx;
                        const double dy = y[(y_start + t) * n_assets] - my;
                        sxx += dx * dx;
                        syy += dy * dy;
                        sxy += dx * dy;
                    }
                    const double denom = sqrt(sxx * syy);
                    if (denom >= 1e-12) {
                        corr = sxy / denom;
                        if (corr > 1.0) corr = 1.0;
                        if (corr < -1.0) corr = -1.0;
                    }
                }
                if (!have_best || fabs(corr) > fabs(best_corr)) {
                    have_best = true;
                    best_corr = corr;
                    best_lag = lag;
                }
            }
            if (have_best && fabs(best_corr) > 0.3) {
                out[count].source = (int)i;
                out[count].target = (int)j;
                out[count].lag_hours = best_lag;
                out[count].correlation = round_to(best_corr, 1000.0);
                out[count].strength = round_to(fabs(best_corr), 1000.0);
                ++count;
            }
        }
    }

    free(returns);
    return count;
}
