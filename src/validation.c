#include "quantcore/validation.h"

#include <math.h>

#define QC_PI 3.14159265358979323846

static double norm_cdf(double x) {
    return 0.5 * erfc(-x / sqrt(2.0));
}

static double round_to(double x, double factor) {
    return round(x * factor) / factor;
}

int qc_deflated_sharpe_ratio(double observed_sr, int num_trials, double skewness, double kurtosis,
                             int annualization_factor, int num_observations, qc_dsr_result_t *out) {
    if (out == NULL || num_trials < 1) return -1;

    const double euler_mascheroni = 0.5772156649015329;
    double expected_max_sr;
    if (num_trials == 1) {
        expected_max_sr = 0.0;
    } else {
        const double log_n = log((double)num_trials);
        const double leading = sqrt(2.0 * log_n);
        const double correction =
            (log(QC_PI) + log(log_n) + 2.0 * euler_mascheroni) / (2.0 * leading);
        expected_max_sr = leading - correction;
    }

    double T;
    bool legacy_fallback;
    if (num_observations >= 0) {
        if (num_observations < 2) return -1;
        T = (double)num_observations;
        legacy_fallback = false;
    } else {
        T = (double)annualization_factor;
        legacy_fallback = true;
    }

    double sr_var =
        (1.0 - skewness * observed_sr + ((kurtosis - 1.0) / 4.0) * observed_sr * observed_sr) / T;
    if (sr_var < 1e-8) sr_var = 1e-8;

    const double z_score = (observed_sr - expected_max_sr) / sqrt(sr_var);
    double prob = norm_cdf(z_score);
    if (prob < 0.0) prob = 0.0;
    if (prob > 1.0) prob = 1.0;

    out->observed_sr = round_to(observed_sr, 1000.0);
    out->expected_max_sr_noise = round_to(expected_max_sr, 1000.0);
    out->dsr_probability = round_to(prob, 10000.0);
    out->is_significant = prob > 0.95;
    out->trials_penalized = num_trials;
    out->variance_denominator_T = (int)T;
    out->legacy_fallback = legacy_fallback;
    return 0;
}

static double nanstd(const double *values, size_t n) {
    double sum = 0.0;
    size_t count = 0;
    for (size_t i = 0; i < n; ++i) {
        if (isfinite(values[i])) {
            sum += values[i];
            ++count;
        }
    }
    if (count == 0) return NAN;
    const double mean = sum / (double)count;
    double sq = 0.0;
    for (size_t i = 0; i < n; ++i) {
        if (isfinite(values[i])) {
            const double d = values[i] - mean;
            sq += d * d;
        }
    }
    return sqrt(sq / (double)count);
}

size_t qc_signal_decay(const double *returns, const double *signal, size_t n, int max_lag,
                       qc_decay_point_t *out, size_t out_cap) {
    if (returns == NULL || signal == NULL || out == NULL || max_lag <= 0 || out_cap == 0) return 0;

    size_t count = 0;
    for (int lag = 1; lag <= max_lag && count < out_cap; ++lag) {
        if ((size_t)lag >= n) break;
        const size_t len = n - (size_t)lag;
        const double *x = signal;
        const double *y = returns + lag;
        double corr = 0.0;
        if (len < 3) {
            corr = 0.0;
        } else {
            const double sx = nanstd(x, len);
            const double sy = nanstd(y, len);
            if ((isfinite(sx) && sx < 1e-12) || (isfinite(sy) && sy < 1e-12)) {
                corr = 0.0;
            } else {
                double sum_x = 0.0, sum_y = 0.0;
                size_t m = 0;
                for (size_t i = 0; i < len; ++i) {
                    if (isfinite(x[i]) && isfinite(y[i])) {
                        sum_x += x[i];
                        sum_y += y[i];
                        ++m;
                    }
                }
                if (m < 3) {
                    corr = 0.0;
                } else {
                    const double mean_x = sum_x / (double)m;
                    const double mean_y = sum_y / (double)m;
                    double cxx = 0.0, cyy = 0.0, cxy = 0.0;
                    for (size_t i = 0; i < len; ++i) {
                        if (isfinite(x[i]) && isfinite(y[i])) {
                            const double dx = x[i] - mean_x;
                            const double dy = y[i] - mean_y;
                            cxx += dx * dx;
                            cyy += dy * dy;
                            cxy += dx * dy;
                        }
                    }
                    if (cxx <= 0.0 || cyy <= 0.0) {
                        corr = 0.0;
                    } else {
                        corr = cxy / sqrt(cxx * cyy);
                        if (!isfinite(corr)) corr = 0.0;
                        if (corr > 1.0) corr = 1.0;
                        if (corr < -1.0) corr = -1.0;
                    }
                }
            }
        }
        out[count].lag = lag;
        out[count].correlation = round_to(corr, 10000.0);
        ++count;
    }
    return count;
}
