#include "quantcore/feature_engine.h"

#include <math.h>
#include <string.h>

void qc_rolling_mean(const double *data, size_t n, int window, double *out) {
    for (size_t i = 0; i < n; ++i) out[i] = NAN;
    if (window <= 0 || n == 0) return;
    const size_t w = (size_t)window;
    double sum = 0.0;
    const size_t initial = w < n ? w : n;
    for (size_t i = 0; i < initial; ++i) sum += data[i];
    for (size_t i = w - 1; i < n; ++i) {
        if (i >= w) sum += data[i] - data[i - w];
        out[i] = sum / (double)w;
    }
}

/* Sample standard deviation (ddof = 1), matching the C++ FeatureEngine. */
static double sample_std_window(const double *data, size_t start, size_t w, double mean) {
    double sq = 0.0;
    for (size_t j = start; j < start + w; ++j) {
        const double d = data[j] - mean;
        sq += d * d;
    }
    return sqrt(sq / (double)(w - 1));
}

void qc_rolling_std(const double *data, size_t n, int window, double *out) {
    for (size_t i = 0; i < n; ++i) out[i] = NAN;
    if (window <= 1 || n == 0) return;
    const size_t w = (size_t)window;
    if (w > n) return;
    double sum = 0.0;
    for (size_t i = 0; i < w; ++i) sum += data[i];
    for (size_t i = w - 1; i < n; ++i) {
        if (i >= w) sum += data[i] - data[i - w];
        const double mean = sum / (double)w;
        out[i] = sample_std_window(data, i + 1 - w, w, mean);
    }
}

void qc_rolling_zscore(const double *data, size_t n, int window, double *out) {
    for (size_t i = 0; i < n; ++i) out[i] = NAN;
    if (window <= 0 || n == 0) return;
    const size_t w = (size_t)window;
    if (w > n) return;
    double sum = 0.0;
    for (size_t i = 0; i < w; ++i) sum += data[i];
    for (size_t i = w - 1; i < n; ++i) {
        if (i >= w) sum += data[i] - data[i - w];
        const double mean = sum / (double)w;
        double std = NAN;
        if (w > 1) std = sample_std_window(data, i + 1 - w, w, mean);
        if (isfinite(std) && std > 1e-10) out[i] = (data[i] - mean) / std;
        else out[i] = 0.0;
    }
}

void qc_order_book_imbalance(const double *bid_vols, const double *ask_vols, size_t n, double *out) {
    for (size_t i = 0; i < n; ++i) {
        const double denom = bid_vols[i] + ask_vols[i];
        out[i] = denom > 1e-10 ? (bid_vols[i] - ask_vols[i]) / denom : 0.0;
    }
}

void qc_queue_imbalance(const double *bid_sizes, const double *ask_sizes, size_t n, double *out) {
    for (size_t i = 0; i < n; ++i) {
        const double denom = bid_sizes[i] + ask_sizes[i];
        out[i] = denom > 1e-10 ? (bid_sizes[i] - ask_sizes[i]) / denom : 0.0;
    }
}

void qc_cumulative_delta(const double *signed_volumes, size_t n, double *out) {
    double cum = 0.0;
    for (size_t i = 0; i < n; ++i) {
        cum += signed_volumes[i];
        out[i] = cum;
    }
}

void qc_delta_imbalance(const double *buy_vols, const double *sell_vols, size_t n, double *out) {
    for (size_t i = 0; i < n; ++i) {
        const double denom = buy_vols[i] + sell_vols[i];
        out[i] = denom > 1e-10 ? (buy_vols[i] - sell_vols[i]) / denom : 0.0;
    }
}

void qc_kyle_lambda(const double *price_changes, const double *signed_volumes, size_t n,
                    int window, double *out) {
    for (size_t i = 0; i < n; ++i) out[i] = NAN;
    if (window <= 1 || n < (size_t)window) return;
    const size_t w = (size_t)window;
    for (size_t i = w - 1; i < n; ++i) {
        double sum_dp_dv = 0.0;
        double sum_dv2 = 0.0;
        for (size_t j = i + 1 - w; j <= i; ++j) {
            sum_dp_dv += price_changes[j] * signed_volumes[j];
            sum_dv2 += signed_volumes[j] * signed_volumes[j];
        }
        out[i] = sum_dv2 > 1e-12 ? sum_dp_dv / sum_dv2 : 0.0;
    }
}

void qc_effective_spread_bps(const double *prices, const double *mids, size_t n, double *out) {
    for (size_t i = 0; i < n; ++i) {
        out[i] = mids[i] > 1e-10 ? 2.0 * fabs(prices[i] - mids[i]) / mids[i] * 10000.0 : 0.0;
    }
}

double qc_vpin(const double *buy_volumes, const double *sell_volumes, size_t n, int buckets) {
    if (buckets <= 0 || n < (size_t)buckets) return 0.0;
    const double bucket_size = (double)n / (double)buckets;
    double total_imbalance = 0.0;
    double total_vol = 0.0;
    for (int b = 0; b < buckets; ++b) {
        size_t start = (size_t)((double)b * bucket_size);
        size_t end = (size_t)((double)(b + 1) * bucket_size);
        if (end > n) end = n;
        double bvol = 0.0, svol = 0.0;
        for (size_t i = start; i < end; ++i) {
            bvol += buy_volumes[i];
            svol += sell_volumes[i];
        }
        total_imbalance += fabs(bvol - svol);
        total_vol += bvol + svol;
    }
    if (total_vol < 1e-10) return 0.0;
    return total_imbalance / total_vol;
}

int qc_intraday_volume_profile(const double *prices, const double *volumes, size_t n, int bins,
                               qc_volume_profile_t *out) {
    if (out == NULL) return -1;
    if (bins < 1 || bins > QC_MAX_VP_BINS) return -1;
    memset(out, 0, sizeof(*out));
    if (n == 0) return 0;

    double min_p = prices[0], max_p = prices[0];
    for (size_t i = 1; i < n; ++i) {
        if (prices[i] < min_p) min_p = prices[i];
        if (prices[i] > max_p) max_p = prices[i];
    }
    if (min_p == max_p) {
        out->poc = min_p;
        out->vah = min_p;
        out->val = min_p;
        return 0;
    }

    const double bin_width = (max_p - min_p) / (double)bins;
    double bin_vol[QC_MAX_VP_BINS];
    double bin_price[QC_MAX_VP_BINS];
    for (int i = 0; i < bins; ++i) {
        bin_vol[i] = 0.0;
        bin_price[i] = min_p + ((double)i + 0.5) * bin_width;
    }
    for (size_t i = 0; i < n; ++i) {
        int idx = (int)((prices[i] - min_p) / bin_width);
        if (idx < 0) idx = 0;
        if (idx > bins - 1) idx = bins - 1;
        bin_vol[idx] += volumes[i];
    }

    int poc_idx = 0;
    for (int i = 1; i < bins; ++i) {
        if (bin_vol[i] > bin_vol[poc_idx]) poc_idx = i;
    }
    out->poc = bin_price[poc_idx];

    double total_vol = 0.0;
    for (int i = 0; i < bins; ++i) total_vol += bin_vol[i];
    const double target = total_vol * 0.70;
    double accum = bin_vol[poc_idx];
    int left = poc_idx, right = poc_idx;
    while (accum < target && (left > 0 || right < bins - 1)) {
        const double lv = left > 0 ? bin_vol[left - 1] : -1.0;
        const double rv = right < bins - 1 ? bin_vol[right + 1] : -1.0;
        if (lv >= rv && left > 0) {
            --left;
            accum += lv;
        } else if (right < bins - 1) {
            ++right;
            accum += rv;
        } else if (left > 0) {
            --left;
            accum += lv;
        } else {
            break;
        }
    }
    out->val = bin_price[left];
    out->vah = bin_price[right];

    out->n_levels = (size_t)bins;
    for (int i = 0; i < bins; ++i) {
        out->levels[i].price = bin_price[i];
        out->levels[i].volume = bin_vol[i];
        out->levels[i].is_poc = (i == poc_idx);
        out->levels[i].in_value_area = (i >= left && i <= right);
    }
    return 0;
}

void qc_rvol(const double *today_volumes, const double *avg_volumes_at_time, size_t n, double *out) {
    for (size_t i = 0; i < n; ++i) {
        out[i] = avg_volumes_at_time[i] > 1e-10 ? today_volumes[i] / avg_volumes_at_time[i] : 1.0;
    }
}

size_t qc_aggregate_ticks_to_bars(const qc_tick_t *ticks, size_t n, int64_t bar_interval_ns,
                                  qc_bar_t *out, size_t out_cap) {
    if (n == 0 || bar_interval_ns <= 0 || out == NULL) return 0;
    if (out_cap < n) return (size_t)-1;

    size_t count = 0;
    int64_t cur_start = (ticks[0].timestamp_ns / bar_interval_ns) * bar_interval_ns;
    double o = ticks[0].price, h = ticks[0].price, l = ticks[0].price, c = ticks[0].price;
    double v = ticks[0].volume;
    for (size_t i = 1; i < n; ++i) {
        const int64_t bar_start = (ticks[i].timestamp_ns / bar_interval_ns) * bar_interval_ns;
        if (bar_start != cur_start) {
            out[count++] = (qc_bar_t){cur_start, o, h, l, c, v};
            cur_start = bar_start;
            o = h = l = c = ticks[i].price;
            v = ticks[i].volume;
        } else {
            if (ticks[i].price > h) h = ticks[i].price;
            if (ticks[i].price < l) l = ticks[i].price;
            c = ticks[i].price;
            v += ticks[i].volume;
        }
    }
    out[count++] = (qc_bar_t){cur_start, o, h, l, c, v};
    return count;
}

double qc_parkinson_volatility(const double *highs, const double *lows, size_t n, int window) {
    if (window <= 0 || n < (size_t)window) return 0.0;
    double sum = 0.0;
    const size_t w = (size_t)window;
    for (size_t i = n - w; i < n; ++i) {
        if (highs[i] > 0.0 && lows[i] > 0.0) {
            const double hl = log(highs[i] / lows[i]);
            sum += hl * hl;
        }
    }
    return sqrt(sum / (4.0 * log(2.0) * (double)w));
}

double qc_garman_klass_volatility(const double *opens, const double *highs, const double *lows,
                                  const double *closes, size_t n, int window) {
    if (window <= 0 || n < (size_t)window) return 0.0;
    double sum = 0.0;
    const size_t w = (size_t)window;
    for (size_t i = n - w; i < n; ++i) {
        if (opens[i] > 0.0 && highs[i] > 0.0 && lows[i] > 0.0 && closes[i] > 0.0) {
            const double hl = log(highs[i] / lows[i]);
            const double co = log(closes[i] / opens[i]);
            sum += 0.5 * hl * hl - (2.0 * log(2.0) - 1.0) * co * co;
        }
    }
    const double var = sum / (double)w;
    return sqrt(var > 0.0 ? var : 0.0);
}
