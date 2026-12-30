#include "quantcore/prediction.h"

#include <float.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static double py_round(double x, double scale) {
    if (!isfinite(x)) return x;
    return rint(x * scale) / scale;
}

static double norm_cdf(double x) { return 0.5 * erfc(-x / sqrt(2.0)); }

static double clampd(double x, double lo, double hi) {
    if (x < lo) return lo;
    if (x > hi) return hi;
    return x;
}

/* ---------- small deterministic RNG (xorshift64* + Box-Muller) ---------- */

static uint64_t rng_next(uint64_t *s) {
    uint64_t x = *s;
    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    *s = x;
    return x * 0x2545F4914F6CDD1DULL;
}

static double rng_uniform(uint64_t *s) {
    return (double)(rng_next(s) >> 11) * (1.0 / 9007199254740992.0);
}

static double rng_normal(uint64_t *s) {
    double u1 = rng_uniform(s);
    if (u1 < 1e-12) u1 = 1e-12;
    const double u2 = rng_uniform(s);
    return sqrt(-2.0 * log(u1)) * cos(2.0 * M_PI * u2);
}

static int rng_poisson(uint64_t *s, double lambda) {
    if (lambda <= 0.0) return 0;
    if (lambda > 30.0) {
        const double v = lambda + sqrt(lambda) * rng_normal(s);
        return v < 0.0 ? 0 : (int)(v + 0.5);
    }
    const double limit = exp(-lambda);
    int k = 0;
    double p = 1.0;
    do {
        ++k;
        p *= rng_uniform(s);
    } while (p > limit);
    return k - 1;
}

static int cmp_double(const void *a, const void *b) {
    const double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}

static double percentile_sorted(const double *sorted, int n, double pct) {
    if (n <= 0) return NAN;
    if (n == 1) return sorted[0];
    const double pos = pct / 100.0 * (double)(n - 1);
    int lo = (int)floor(pos);
    if (lo < 0) lo = 0;
    if (lo > n - 2) lo = n - 2;
    const double frac = pos - (double)lo;
    return sorted[lo] + (sorted[lo + 1] - sorted[lo]) * frac;
}

/* ---------- indicators ---------- */

static void ema_series(const double *x, size_t n, double alpha, double *out) {
    if (n == 0) return;
    out[0] = x[0];
    for (size_t i = 1; i < n; ++i) out[i] = (1.0 - alpha) * out[i - 1] + alpha * x[i];
}

static int rolling_std(const double *x, size_t window, size_t i, double *out) {
    if (i + 1 < window) return 0;
    double sum = 0.0;
    for (size_t k = i + 1 - window; k <= i; ++k) sum += x[k];
    const double mean = sum / (double)window;
    double sq = 0.0;
    for (size_t k = i + 1 - window; k <= i; ++k) {
        const double d = x[k] - mean;
        sq += d * d;
    }
    *out = window > 1 ? sqrt(sq / (double)(window - 1)) : 0.0;
    return 1;
}

int qc_predict_indicators(const qc_bar_t *bars, size_t n, qc_indicator_row_t *out) {
    if (n == 0) return 0;
    if (out == NULL || bars == NULL) return -1;

    double *close = malloc(n * sizeof(double));
    double *high = malloc(n * sizeof(double));
    double *low = malloc(n * sizeof(double));
    double *vol = malloc(n * sizeof(double));
    double *ema9 = malloc(n * sizeof(double));
    double *ema12 = malloc(n * sizeof(double));
    double *ema21 = malloc(n * sizeof(double));
    double *ema26 = malloc(n * sizeof(double));
    double *ema50 = malloc(n * sizeof(double));
    double *macd = malloc(n * sizeof(double));
    double *sig = malloc(n * sizeof(double));
    double *tr = malloc(n * sizeof(double));
    double *atr = malloc(n * sizeof(double));
    double *rsigain = malloc(n * sizeof(double));
    double *vwap = malloc(n * sizeof(double));
    double *vstd = malloc(n * sizeof(double));
    double *tmp = malloc(n * sizeof(double));
    if (!close || !high || !low || !vol || !ema9 || !ema12 || !ema21 || !ema26 || !ema50 ||
        !macd || !sig || !tr || !atr || !rsigain || !vwap || !vstd || !tmp) {
        free(close); free(high); free(low); free(vol); free(ema9); free(ema12); free(ema21);
        free(ema26); free(ema50); free(macd); free(sig); free(tr); free(atr);
        free(rsigain); free(vwap); free(vstd); free(tmp);
        return -1;
    }

    for (size_t i = 0; i < n; ++i) {
        close[i] = bars[i].close;
        high[i] = bars[i].high;
        low[i] = bars[i].low;
        vol[i] = bars[i].volume;
    }

    ema_series(close, n, 2.0 / 10.0, ema9);
    ema_series(close, n, 2.0 / 22.0, ema21);
    ema_series(close, n, 2.0 / 51.0, ema50);
    ema_series(close, n, 2.0 / 13.0, ema12);
    ema_series(close, n, 2.0 / 27.0, ema26);
    for (size_t i = 0; i < n; ++i) macd[i] = ema12[i] - ema26[i];
    ema_series(macd, n, 2.0 / 10.0, sig);

    /* RSI: pandas ewm(alpha=1/14, adjust=True), min_periods=14. */
    const double ra = 1.0 / 14.0;
    double sg = 0.0, sl = 0.0, w = 1.0;
    for (size_t i = 0; i < n; ++i) {
        double g = 0.0, l = 0.0;
        if (i > 0) {
            const double d = close[i] - close[i - 1];
            if (d > 0) g = d;
            else if (d < 0) l = -d;
        }
        if (i == 0) {
            sg = g;
            sl = l;
            w = 1.0;
        } else {
            sg = (1.0 - ra) * sg + g;
            sl = (1.0 - ra) * sl + l;
            w = (1.0 - ra) * w + 1.0;
        }
        if (i >= 13) {
            double gain = sg / w;
            double loss = sl / w;
            if (loss == 0.0) loss = 1e-9;
            const double rs = gain / loss;
            rsigain[i] = 100.0 - 100.0 / (1.0 + rs);
        } else {
            rsigain[i] = NAN;
        }
    }

    /* ATR: Wilder RMA (adjust=False), min_periods=14, then bfill. */
    tr[0] = high[0] - low[0];
    for (size_t i = 1; i < n; ++i) {
        const double a = high[i] - low[i];
        const double b = fabs(high[i] - close[i - 1]);
        const double c = fabs(low[i] - close[i - 1]);
        tr[i] = fmax(a, fmax(b, c));
    }
    atr[0] = tr[0];
    for (size_t i = 1; i < n; ++i) atr[i] = (1.0 - ra) * atr[i - 1] + ra * tr[i];
    for (size_t i = 0; i < n; ++i) {
        if (i < 13) atr[i] = n > 13 ? atr[13] : NAN;
    }

    /* Cumulative VWAP and its 20-bar standard deviation. */
    double cum_pv = 0.0, cum_v = 0.0;
    for (size_t i = 0; i < n; ++i) {
        const double tp = (high[i] + low[i] + close[i]) / 3.0;
        cum_pv += tp * vol[i];
        cum_v += vol[i];
        const double denom = cum_v == 0.0 ? 1e-9 : cum_v;
        vwap[i] = cum_pv / denom;
        tmp[i] = close[i] - vwap[i];
    }
    double first_defined = NAN;
    for (size_t i = 0; i < n; ++i) {
        double s = NAN;
        if (rolling_std(tmp, 20, i, &s)) {
            if (s == 0.0) s = 1e-9;
            vstd[i] = s;
            if (i == 19) first_defined = s;
        } else {
            vstd[i] = NAN;
        }
    }
    if (n >= 20) {
        for (size_t i = 0; i < 19 && i < n; ++i) vstd[i] = first_defined;
    }

    for (size_t i = 0; i < n; ++i) {
        qc_indicator_row_t *r = &out[i];
        memset(r, 0, sizeof(*r));
        r->ema9 = ema9[i];
        r->ema21 = ema21[i];
        r->ema50 = ema50[i];
        r->macd = macd[i];
        r->macd_signal = sig[i];
        r->macd_hist = macd[i] - sig[i];
        r->rsi = rsigain[i];
        r->atr = atr[i];
        r->vwap = vwap[i];
        r->vwap_std = vstd[i];

        double mean = 0.0, sd = NAN;
        const int have_bb = rolling_std(close, 20, i, &sd);
        if (have_bb) {
            double sum = 0.0;
            for (size_t k = i + 1 - 20; k <= i; ++k) sum += close[k];
            mean = sum / 20.0;
            if (sd == 0.0) sd = 1e-9;
            r->bb_upper = mean + 2.0 * sd;
            r->bb_lower = mean - 2.0 * sd;
            r->bb_width = (r->bb_upper - r->bb_lower) / mean;
            r->bb_pct_b = (close[i] - r->bb_lower) / (r->bb_upper - r->bb_lower);
        } else {
            r->bb_upper = r->bb_lower = r->bb_width = r->bb_pct_b = NAN;
        }
        r->kc_upper = ema21[i] + 1.5 * atr[i];
        r->kc_lower = ema21[i] - 1.5 * atr[i];
        r->ttm_squeeze = have_bb && isfinite(r->bb_lower) && isfinite(r->bb_upper) &&
                         (r->bb_lower > r->kc_lower) && (r->bb_upper < r->kc_upper);
    }

    free(close); free(high); free(low); free(vol); free(ema9); free(ema12); free(ema21);
    free(ema26); free(ema50); free(macd); free(sig); free(tr); free(atr);
    free(rsigain); free(vwap); free(vstd); free(tmp);
    return 0;
}

/* ---------- Hurst / OU / volume profile ---------- */

double qc_estimate_hurst(const double *prices, size_t n, int max_lags) {
    if (prices == NULL || max_lags < 3 || n < (size_t)max_lags * 2) return 0.50;
    const int count = max_lags - 2;
    double sx = 0.0, sy = 0.0;
    double *lx = malloc((size_t)count * sizeof(double));
    double *ly = malloc((size_t)count * sizeof(double));
    if (!lx || !ly) {
        free(lx);
        free(ly);
        return 0.50;
    }
    for (int j = 0; j < count; ++j) {
        const int lag = j + 2;
        const size_t m = n - (size_t)lag;
        double sum = 0.0;
        for (size_t i = 0; i < m; ++i) sum += prices[i + lag] - prices[i];
        const double mean = sum / (double)m;
        double sq = 0.0;
        for (size_t i = 0; i < m; ++i) {
            const double d = (prices[i + lag] - prices[i]) - mean;
            sq += d * d;
        }
        double sd = sqrt(sq / (double)m);
        if (sd <= 1e-9) sd = 1e-9;
        lx[j] = log((double)lag);
        ly[j] = log(sd);
        sx += lx[j];
        sy += ly[j];
    }
    const double mx = sx / (double)count, my = sy / (double)count;
    double cov = 0.0, var = 0.0;
    for (int j = 0; j < count; ++j) {
        cov += (lx[j] - mx) * (ly[j] - my);
        var += (lx[j] - mx) * (lx[j] - mx);
    }
    free(lx);
    free(ly);
    if (var <= 0.0) return 0.50;
    return clampd(cov / var, 0.05, 0.95);
}

int qc_estimate_ou(const double *prices, size_t n, double *theta, double *mu, double *sigma) {
    if (prices == NULL || theta == NULL || mu == NULL || sigma == NULL || n < 2) return -1;
    double mean_p = 0.0;
    for (size_t i = 0; i < n; ++i) mean_p += prices[i];
    mean_p /= (double)n;
    if (n < 15) {
        *theta = 0.05;
        *mu = mean_p;
        *sigma = 0.01;
        return 0;
    }
    const size_t m = n - 1;
    double sx = 0.0, sy = 0.0;
    for (size_t i = 0; i < m; ++i) {
        sx += prices[i];
        sy += prices[i + 1] - prices[i];
    }
    const double mx = sx / (double)m, my = sy / (double)m;
    double cov = 0.0, var = 0.0;
    for (size_t i = 0; i < m; ++i) {
        const double x = prices[i] - mx;
        const double y = (prices[i + 1] - prices[i]) - my;
        cov += x * y;
        var += x * x;
    }
    if (var <= 0.0) return -1;
    const double slope = cov / var;
    const double intercept = my - slope * mx;
    if (slope >= 0.0) {
        *theta = 0.02;
        *mu = mean_p;
    } else {
        *theta = clampd(-slope, 0.01, 1.5);
        *mu = (-slope > 1e-8) ? intercept / -slope : mean_p;
    }
    double resid_sq = 0.0;
    for (size_t i = 0; i < m; ++i) {
        const double r = (prices[i + 1] - prices[i]) - (intercept + slope * prices[i]);
        resid_sq += r * r;
    }
    *sigma = fmax(1e-4, sqrt(resid_sq / (double)m));
    return 0;
}

int qc_predict_volume_profile(const double *prices, const double *volumes, size_t n, int bins,
                              qc_volume_profile_t *out) {
    if (out == NULL || bins < 1 || bins > QC_MAX_VP_BINS) return -1;
    memset(out, 0, sizeof(*out));
    if (prices == NULL || volumes == NULL || n == 0) return 0;
    double min_p = prices[0], max_p = prices[0];
    for (size_t i = 1; i < n; ++i) {
        if (prices[i] < min_p) min_p = prices[i];
        if (prices[i] > max_p) max_p = prices[i];
    }
    if (min_p == max_p) {
        out->poc = out->vah = out->val = min_p;
        return 0;
    }
    double *edges = malloc(((size_t)bins + 1) * sizeof(double));
    double *bin_vol = calloc((size_t)bins, sizeof(double));
    if (!edges || !bin_vol) {
        free(edges);
        free(bin_vol);
        return -1;
    }
    for (int k = 0; k <= bins; ++k) edges[k] = min_p + (max_p - min_p) * (double)k / (double)bins;
    for (size_t i = 0; i < n; ++i) {
        /* np.digitize(prices, edges) - 1 */
        int lo = 0, hi = bins; /* first index with edge[index] > x */
        while (lo < hi) {
            const int mid = (lo + hi) / 2;
            if (prices[i] < edges[mid]) hi = mid;
            else lo = mid + 1;
        }
        int idx = lo - 1;
        if (idx < 0) idx = 0;
        if (idx > bins - 1) idx = bins - 1;
        bin_vol[idx] += volumes[i];
    }
    int poc_idx = 0;
    for (int k = 1; k < bins; ++k) {
        if (bin_vol[k] > bin_vol[poc_idx]) poc_idx = k;
    }
    const double poc = (edges[poc_idx] + edges[poc_idx + 1]) / 2.0;
    double total = 0.0;
    for (int k = 0; k < bins; ++k) total += bin_vol[k];
    const double target = total * 0.70;
    double accum = bin_vol[poc_idx];
    int left = poc_idx, right = poc_idx;
    while (accum < target && (left > 0 || right < bins - 1)) {
        const double next_left = left > 0 ? bin_vol[left - 1] : -1.0;
        const double next_right = right < bins - 1 ? bin_vol[right + 1] : -1.0;
        if (next_left >= next_right && left > 0) {
            --left;
            accum += next_left;
        } else if (right < bins - 1) {
            ++right;
            accum += next_right;
        } else if (left > 0) {
            --left;
            accum += next_left;
        } else {
            break;
        }
    }
    out->poc = poc;
    out->val = (edges[left] + edges[left + 1]) / 2.0;
    out->vah = (edges[right] + edges[right + 1]) / 2.0;
    out->n_levels = (size_t)bins;
    for (int k = 0; k < bins; ++k) {
        qc_vp_level_t *lv = &out->levels[k];
        lv->price = (edges[k] + edges[k + 1]) / 2.0;
        lv->volume = bin_vol[k];
        lv->is_poc = k == poc_idx;
        lv->in_value_area = left <= k && k <= right;
    }
    free(edges);
    free(bin_vol);
    return 0;
}

/* ---------- closed-form probabilities ---------- */

double qc_barrier_hit_prob(double s0, double barrier, double t, double mu, double sigma) {
    if (s0 <= 0 || barrier <= 0 || t <= 0 || sigma <= 1e-6) return 0.0;
    const double b = log(barrier / s0);
    const double mu_prime = mu - 0.5 * sigma * sigma;
    const double vol_sqrt_t = sigma * sqrt(t);
    if (vol_sqrt_t <= 1e-9) return 0.0;
    const double power = clampd(2.0 * b * mu_prime / (sigma * sigma), -60.0, 60.0);
    double prob;
    if (barrier > s0) {
        const double t1 = norm_cdf((-b + mu_prime * t) / vol_sqrt_t);
        const double t2 = exp(power) * norm_cdf((-b - mu_prime * t) / vol_sqrt_t);
        prob = t1 + t2;
    } else {
        const double t1 = norm_cdf((b - mu_prime * t) / vol_sqrt_t);
        const double t2 = exp(power) * norm_cdf((b + mu_prime * t) / vol_sqrt_t);
        prob = t1 + t2;
    }
    return clampd(prob, 0.0, 1.0);
}

double qc_terminal_prob(double s0, double barrier, double t, double mu, double sigma) {
    if (s0 <= 0 || barrier <= 0 || t <= 0 || sigma <= 1e-6) return 0.0;
    const double b = log(barrier / s0);
    const double mu_prime = mu - 0.5 * sigma * sigma;
    const double vol_sqrt_t = sigma * sqrt(t);
    if (vol_sqrt_t <= 1e-9) return 0.0;
    if (barrier > s0) return norm_cdf((-b + mu_prime * t) / vol_sqrt_t);
    return norm_cdf((b - mu_prime * t) / vol_sqrt_t);
}

void qc_sim_jump_diffusion(double s0, double t_years, int steps, double mu, double sigma,
                           int num_paths, double gravity_target, double theta, uint64_t seed,
                           double *out) {
    if (out == NULL || steps < 1 || num_paths < 1) return;
    const double dt = t_years / (double)steps;
    const double lambda_jump = 2.5;
    const double jump_std = fmax(0.04, sigma * 0.25);
    uint64_t rng = seed != 0 ? seed : 0x9E3779B97F4A7C15ULL;
    for (int p = 0; p < num_paths; ++p) out[(size_t)p * (size_t)(steps + 1)] = s0;
    for (int t = 1; t <= steps; ++t) {
        for (int p = 0; p < num_paths; ++p) {
            const size_t base = (size_t)p * (size_t)(steps + 1);
            const double prev = out[base + (size_t)t - 1];
            const double z = rng_normal(&rng);
            const int nj = rng_poisson(&rng, lambda_jump * dt);
            double jumps = 0.0;
            if (nj > 0) jumps = (double)nj * rng_normal(&rng) * jump_std;
            double mr_drift = 0.0;
            if (gravity_target > 1e-6 && theta > 0.0) {
                mr_drift = theta * log(fmax(gravity_target, 1e-6) / fmax(prev, 1e-6));
            }
            const double drift_term = (mu + mr_drift - 0.5 * sigma * sigma) * dt;
            const double diffusion = sigma * sqrt(dt) * z;
            double next = prev * exp(clampd(drift_term + diffusion + jumps, -0.7, 0.7));
            if (next < s0 * 0.05) next = s0 * 0.05;
            out[base + (size_t)t] = next;
        }
    }
}

/* ---------- ensemble forecast ---------- */

static void set_str(char *dst, size_t cap, const char *src) {
    snprintf(dst, cap, "%s", src);
}

int qc_analyze_and_predict(const qc_bar_t *bars, size_t n, int horizon_steps,
                           int num_simulations, qc_prediction_t *out) {
    if (bars == NULL || out == NULL || n < 20 || horizon_steps < 1 ||
        horizon_steps > QC_PRED_MAX_HORIZON || num_simulations < 1)
        return -1;
    memset(out, 0, sizeof(*out));

    qc_indicator_row_t *rows = malloc(n * sizeof(*rows));
    double *prices = malloc(n * sizeof(double));
    double *volumes = malloc(n * sizeof(double));
    double *sim = malloc((size_t)num_simulations * (size_t)(horizon_steps + 1) * sizeof(double));
    double *col = malloc((size_t)num_simulations * sizeof(double));
    if (!rows || !prices || !volumes || !sim || !col) {
        free(rows); free(prices); free(volumes); free(sim); free(col);
        return -1;
    }
    for (size_t i = 0; i < n; ++i) {
        prices[i] = bars[i].close;
        volumes[i] = bars[i].volume;
    }
    if (qc_predict_indicators(bars, n, rows) != 0) {
        free(rows); free(prices); free(volumes); free(sim); free(col);
        return -1;
    }
    const qc_indicator_row_t *last = &rows[n - 1];
    const double current_price = prices[n - 1];

    const double hurst = qc_estimate_hurst(prices, n, 20);
    const double atr = last->atr;
    const size_t vol_start = n >= 30 ? n - 30 : 0;
    const size_t vol_count = n - vol_start;
    double log_sum = 0.0;
    for (size_t i = 1; i < vol_count; ++i) log_sum += log(prices[vol_start + i] / prices[vol_start + i - 1]);
    const double log_mean = vol_count > 1 ? log_sum / (double)(vol_count - 1) : 0.0;
    double log_sq = 0.0;
    for (size_t i = 1; i < vol_count; ++i) {
        const double d = log(prices[vol_start + i] / prices[vol_start + i - 1]) - log_mean;
        log_sq += d * d;
    }
    double volatility_daily =
        (vol_count > 1 ? sqrt(log_sq / (double)(vol_count - 1)) : 0.0) * sqrt(252.0);
    if (!isfinite(volatility_daily)) volatility_daily = 0.25;

    const double ema9 = last->ema9, ema21 = last->ema21, ema50 = last->ema50;
    const double rsi = last->rsi, macd_hist = last->macd_hist;
    const int is_squeeze = last->ttm_squeeze;

    if (is_squeeze) {
        set_str(out->regime, sizeof(out->regime), "VOLATILITY_SQUEEZE");
        set_str(out->regime_description, sizeof(out->regime_description),
                "Price compression inside Keltner Channels. Massive directional breakout imminent.");
        set_str(out->bias, sizeof(out->bias), "NEUTRAL");
    } else if (ema9 > ema21 && ema21 > ema50 && rsi > 52 && macd_hist > 0) {
        set_str(out->regime, sizeof(out->regime), "TRENDING_BULL");
        set_str(out->regime_description, sizeof(out->regime_description),
                "Strong upward momentum with aligned multi-timeframe moving averages.");
        set_str(out->bias, sizeof(out->bias), "BULLISH");
    } else if (ema9 < ema21 && ema21 < ema50 && rsi < 48 && macd_hist < 0) {
        set_str(out->regime, sizeof(out->regime), "TRENDING_BEAR");
        set_str(out->regime_description, sizeof(out->regime_description),
                "Sustained downward momentum with bearish moving average stack.");
        set_str(out->bias, sizeof(out->bias), "BEARISH");
    } else if (hurst < 0.45 || fabs(rsi - 50.0) > 20.0) {
        set_str(out->regime, sizeof(out->regime), "MEAN_REVERTING");
        set_str(out->regime_description, sizeof(out->regime_description),
                "Anti-persistent price action. Tendency to revert back to statistical equilibrium.");
        set_str(out->bias, sizeof(out->bias),
                rsi < 35.0 ? "OVERSOLD_REVERSAL" : (rsi > 65.0 ? "OVERBOUGHT_REVERSAL" : "MEAN_REVERT"));
    } else {
        set_str(out->regime, sizeof(out->regime), "CONSOLIDATION");
        set_str(out->regime_description, sizeof(out->regime_description),
                "Directionless chop with balanced order flow. Range-bound execution favored.");
        set_str(out->bias, sizeof(out->bias), "NEUTRAL");
    }

    double theta = 0.0, mu = 0.0, ou_sigma = 0.0;
    qc_estimate_ou(prices, n, &theta, &mu, &ou_sigma);
    qc_predict_volume_profile(prices, volumes, n, 20, &out->vprofile);
    const double poc = py_round(out->vprofile.poc, 100.0);
    const double vah = py_round(out->vprofile.vah, 100.0);
    const double val = py_round(out->vprofile.val, 100.0);

    const size_t mom_start = n >= 15 ? n - 15 : 0;
    double msum = 0.0;
    const size_t mcount = n - mom_start - 1;
    for (size_t i = mom_start + 1; i < n; ++i) msum += log(prices[i] / prices[i - 1]);
    double momentum_drift = mcount > 0 ? (msum / (double)mcount) * 252.0 : 0.0;
    momentum_drift = clampd(momentum_drift, -1.5, 1.5);

    double w_mom, w_mr;
    if (strcmp(out->regime, "TRENDING_BULL") == 0 || strcmp(out->regime, "TRENDING_BEAR") == 0) {
        w_mom = 0.70; w_mr = 0.30;
    } else if (strcmp(out->regime, "MEAN_REVERTING") == 0) {
        w_mom = 0.20; w_mr = 0.80;
    } else if (strcmp(out->regime, "VOLATILITY_SQUEEZE") == 0) {
        w_mom = 0.50; w_mr = 0.50;
    } else {
        w_mom = 0.40; w_mr = 0.60;
    }

    const double dt = 1.0 / 252.0;
    const double gravity_target = mu * 0.6 + poc * 0.4;
    double p_ou = current_price, p_mom = current_price;
    out->base_path[0] = out->ou_path[0] = out->momentum_path[0] = current_price;
    for (int step = 1; step <= horizon_steps; ++step) {
        const double d_ou = theta * (gravity_target - p_ou) * dt;
        p_ou += d_ou;
        const double decay = pow(0.92, (double)step);
        p_mom *= exp(momentum_drift * dt * decay);
        const double p_base = w_mom * p_mom + w_mr * p_ou;
        out->ou_path[step] = p_ou;
        out->momentum_path[step] = p_mom;
        out->base_path[step] = p_base;
    }

    /* Monte Carlo cone. */
    uint64_t rng = 42;
    for (int p = 0; p < num_simulations; ++p) sim[(size_t)p * (size_t)(horizon_steps + 1)] = current_price;
    const double effective_drift =
        momentum_drift * w_mom + (theta * (gravity_target - current_price) / current_price) * w_mr;
    for (int t = 1; t <= horizon_steps; ++t) {
        for (int p = 0; p < num_simulations; ++p) {
            const size_t base = (size_t)p * (size_t)(horizon_steps + 1);
            const double z = rng_normal(&rng);
            const double drift_term = (effective_drift - 0.5 * volatility_daily * volatility_daily) * dt;
            const double diffusion = volatility_daily * sqrt(dt) * z;
            sim[base + (size_t)t] = sim[base + (size_t)t - 1] * exp(drift_term + diffusion);
        }
    }
    for (int t = 0; t <= horizon_steps; ++t) {
        for (int p = 0; p < num_simulations; ++p) col[p] = sim[(size_t)p * (size_t)(horizon_steps + 1) + (size_t)t];
        qsort(col, (size_t)num_simulations, sizeof(double), cmp_double);
        out->cone_p5[t] = py_round(percentile_sorted(col, num_simulations, 5.0), 100.0);
        out->cone_p25[t] = py_round(percentile_sorted(col, num_simulations, 25.0), 100.0);
        out->cone_p50[t] = py_round(percentile_sorted(col, num_simulations, 50.0), 100.0);
        out->cone_p75[t] = py_round(percentile_sorted(col, num_simulations, 75.0), 100.0);
        out->cone_p95[t] = py_round(percentile_sorted(col, num_simulations, 95.0), 100.0);
    }
    for (int p = 0; p < num_simulations; ++p) col[p] = sim[(size_t)p * (size_t)(horizon_steps + 1) + (size_t)horizon_steps];
    qsort(col, (size_t)num_simulations, sizeof(double), cmp_double);
    const double bull_target = py_round(percentile_sorted(col, num_simulations, 85.0), 100.0);
    const double base_target = out->cone_p50[horizon_steps];
    const double bear_target = py_round(percentile_sorted(col, num_simulations, 15.0), 100.0);
    int bull_count = 0, bear_count = 0;
    for (int p = 0; p < num_simulations; ++p) {
        if (col[p] > current_price * 1.01) ++bull_count;
        if (col[p] < current_price * 0.99) ++bear_count;
    }
    double prob_bull = (double)bull_count / (double)num_simulations;
    double prob_bear = (double)bear_count / (double)num_simulations;
    double prob_base = fmax(0.0, 1.0 - (prob_bull + prob_bear));
    const double tot_prob = prob_bull + prob_base + prob_bear;
    if (tot_prob > 0.0) {
        prob_bull = py_round(prob_bull / tot_prob * 100.0, 10.0);
        prob_base = py_round(prob_base / tot_prob * 100.0, 10.0);
        prob_bear = py_round(prob_bear / tot_prob * 100.0, 10.0);
    }

    out->bull_target = bull_target;
    out->bull_move_pct = py_round((bull_target - current_price) / current_price * 100.0, 100.0);
    out->bull_prob_pct = prob_bull;
    out->base_target = base_target;
    out->base_move_pct = py_round((base_target - current_price) / current_price * 100.0, 100.0);
    out->base_prob_pct = prob_base;
    out->bear_target = bear_target;
    out->bear_move_pct = py_round((bear_target - current_price) / current_price * 100.0, 100.0);
    out->bear_prob_pct = prob_bear;

    const int is_bull_bias = strcmp(out->bias, "BULLISH") == 0 || strcmp(out->bias, "OVERSOLD_REVERSAL") == 0;
    const int is_bear_bias = strcmp(out->bias, "BEARISH") == 0 || strcmp(out->bias, "OVERBOUGHT_REVERSAL") == 0;
    double entry_low, entry_high, stop_loss, target_1, target_2, rr_ratio;
    int conviction;
    if (is_bull_bias || prob_bull > prob_bear + 10.0) {
        set_str(out->action, sizeof(out->action), "LONG");
        entry_low = py_round(current_price - 0.3 * atr, 100.0);
        entry_high = py_round(current_price + 0.1 * atr, 100.0);
        stop_loss = py_round(current_price - 1.5 * atr, 100.0);
        target_1 = py_round(current_price + 1.5 * atr, 100.0);
        target_2 = py_round(current_price + 3.0 * atr, 100.0);
        const double risk = fmax(0.01, current_price - stop_loss);
        const double reward = target_1 - current_price;
        rr_ratio = py_round(reward / risk, 100.0);
        conviction = 50 + (int)(fabs(prob_bull - prob_bear) * 0.7) + (is_squeeze ? 10 : 20);
        if (conviction > 95) conviction = 95;
    } else if (is_bear_bias || prob_bear > prob_bull + 10.0) {
        set_str(out->action, sizeof(out->action), "SHORT");
        entry_high = py_round(current_price + 0.3 * atr, 100.0);
        entry_low = py_round(current_price - 0.1 * atr, 100.0);
        stop_loss = py_round(current_price + 1.5 * atr, 100.0);
        target_1 = py_round(current_price - 1.5 * atr, 100.0);
        target_2 = py_round(current_price - 3.0 * atr, 100.0);
        const double risk = fmax(0.01, stop_loss - current_price);
        const double reward = current_price - target_1;
        rr_ratio = py_round(reward / risk, 100.0);
        conviction = 50 + (int)(fabs(prob_bear - prob_bull) * 0.7) + (is_squeeze ? 10 : 20);
        if (conviction > 95) conviction = 95;
    } else {
        set_str(out->action, sizeof(out->action), "WAIT / RANGE TRADE");
        entry_low = py_round(val, 100.0);
        entry_high = py_round(vah, 100.0);
        stop_loss = py_round(val - atr, 100.0);
        target_1 = py_round(poc, 100.0);
        target_2 = py_round(vah, 100.0);
        rr_ratio = 1.5;
        conviction = 45;
    }
    out->entry_low = entry_low;
    out->entry_high = entry_high;
    out->stop_loss = stop_loss;
    out->target_1 = target_1;
    out->target_2 = target_2;
    out->rr_ratio = rr_ratio;
    out->conviction = conviction;
    out->horizon_steps = horizon_steps;

    for (int s = 1; s <= horizon_steps; ++s) {
        out->forecast_expected[s] = py_round(out->base_path[s], 100.0);
        out->forecast_pct[s] =
            py_round((out->base_path[s] - current_price) / current_price * 100.0, 100.0);
    }

    out->current_price = py_round(current_price, 100.0);
    out->hurst = py_round(hurst, 1000.0);
    out->annualized_volatility_pct = py_round(volatility_daily * 100.0, 10.0);
    out->atr = py_round(atr, 100.0);
    out->mean_reversion_gravity = py_round(gravity_target, 100.0);
    out->resistance_2 = py_round(current_price + 2.0 * atr, 100.0);
    out->resistance_1 = py_round(current_price + 1.0 * atr, 100.0);
    out->poc = poc;
    out->vah = vah;
    out->val = val;
    out->support_1 = py_round(current_price - 1.0 * atr, 100.0);
    out->support_2 = py_round(current_price - 2.0 * atr, 100.0);
    out->vwap = py_round(last->vwap, 100.0);
    out->tech_rsi = py_round(rsi, 10.0);
    out->tech_macd_hist = py_round(macd_hist, 1000.0);
    out->tech_ema9 = py_round(ema9, 100.0);
    out->tech_ema21 = py_round(ema21, 100.0);
    out->tech_ema50 = py_round(ema50, 100.0);
    out->tech_bb_upper = py_round(last->bb_upper, 100.0);
    out->tech_bb_lower = py_round(last->bb_lower, 100.0);
    out->tech_ttm_squeeze = is_squeeze;

    free(rows); free(prices); free(volumes); free(sim); free(col);
    return 0;
}

/* ---------- walk-forward reviewer ---------- */

int qc_review_predictions(const qc_bar_t *bars, size_t n, int walk_forward_bars,
                          int forecast_horizon, qc_review_t *out) {
    if (bars == NULL || out == NULL || walk_forward_bars < 1 || forecast_horizon < 1 ||
        forecast_horizon > QC_PRED_MAX_HORIZON || n < (size_t)walk_forward_bars + 25)
        return -1;
    memset(out, 0, sizeof(*out));

    double *prices = malloc(n * sizeof(double));
    if (!prices) return -1;
    for (size_t i = 0; i < n; ++i) prices[i] = bars[i].close;

    const size_t start_idx = (n > (size_t)(walk_forward_bars + forecast_horizon))
                                 ? n - (size_t)walk_forward_bars - (size_t)forecast_horizon
                                 : 25;
    const size_t begin = start_idx < 25 ? 25 : start_idx;
    const int overlay_interval = (int)((n - (size_t)forecast_horizon - begin) / 4);
    const int interval = overlay_interval < 1 ? 1 : overlay_interval;

    double equity = 10000.0;
    int total = 0, hits = 0;
    double sum_abs = 0.0, sum_sq = 0.0, sum_pct = 0.0;
    qc_prediction_t pred;

    for (size_t t = begin; t + (size_t)forecast_horizon < n; ++t) {
        if (qc_analyze_and_predict(bars, t + 1, forecast_horizon, 200, &pred) != 0) continue;
        const double base_p = prices[t];
        const double pred_future = py_round(pred.base_path[forecast_horizon], 100.0);
        const double actual = prices[t + (size_t)forecast_horizon];
        const int pred_dir = pred_future > base_p ? 1 : -1;
        const int actual_dir = actual > base_p ? 1 : -1;
        const int hit = pred_dir == actual_dir;
        if (hit) ++hits;
        ++total;
        const double abs_err = fabs(pred_future - actual);
        const double sq_err = (pred_future - actual) * (pred_future - actual);
        const double pct_err = abs_err / actual * 100.0;
        sum_abs += abs_err;
        sum_sq += sq_err;
        sum_pct += pct_err;
        const double ret = (actual - base_p) / base_p;
        equity *= 1.0 + ret * (double)pred_dir;

        qc_review_eval_t ev;
        ev.bar_index = (int)t;
        ev.anchor_price = py_round(base_p, 100.0);
        ev.predicted_price = pred_future;
        ev.actual_price = py_round(actual, 100.0);
        ev.predicted_up = pred_dir > 0;
        ev.actual_up = actual_dir > 0;
        ev.hit = hit;
        ev.abs_error = py_round(abs_err, 100.0);
        ev.pct_error = py_round(pct_err, 100.0);
        if (out->n_samples < 10) out->samples[out->n_samples++] = ev;
        else {
            memmove(&out->samples[0], &out->samples[1], 9 * sizeof(ev));
            out->samples[9] = ev;
        }

        if (((int)t - (int)begin) % interval == 0 && out->n_overlays < QC_PRED_MAX_OVERLAYS) {
            qc_review_overlay_t *ov = &out->overlays[out->n_overlays++];
            memset(ov, 0, sizeof(*ov));
            ov->anchor_idx = (int)t;
            ov->horizon = forecast_horizon;
            ov->anchor_price = base_p;
            ov->predicted_path[0] = py_round(base_p, 100.0);
            for (int s = 1; s <= forecast_horizon; ++s)
                ov->predicted_path[s] = py_round(pred.base_path[s], 100.0);
            for (int s = 0; s <= forecast_horizon; ++s)
                ov->actual_path[s] = py_round(prices[t + (size_t)s], 100.0);
            set_str(ov->regime_at_time, sizeof(ov->regime_at_time), pred.regime);
            ov->hit = hit;
        }
    }

    if (total == 0) {
        free(prices);
        return -1;
    }
    out->total_evaluations = total;
    const double hit_rate = (double)hits / (double)total * 100.0;
    const double mae = sum_abs / (double)total;
    const double rmse = sqrt(sum_sq / (double)total);
    const double mape = sum_pct / (double)total;
    out->directional_hit_rate_pct = py_round(hit_rate, 100.0);
    out->mae = py_round(mae, 100.0);
    out->rmse = py_round(rmse, 100.0);
    out->mape_pct = py_round(mape, 100.0);
    if (hit_rate >= 62.0 && mape < 4.0) {
        set_str(out->model_grade, sizeof(out->model_grade), "A (Institutional Alpha)");
        set_str(out->quality_status, sizeof(out->quality_status), "EXCELLENT");
    } else if (hit_rate >= 54.0 && mape < 6.0) {
        set_str(out->model_grade, sizeof(out->model_grade), "B+ (Statistical Edge)");
        set_str(out->quality_status, sizeof(out->quality_status), "GOOD");
    } else if (hit_rate >= 48.0) {
        set_str(out->model_grade, sizeof(out->model_grade), "B (Marginal Edge)");
        set_str(out->quality_status, sizeof(out->quality_status), "ACCEPTABLE");
    } else {
        set_str(out->model_grade, sizeof(out->model_grade), "C- (Underperforming / Drift)");
        set_str(out->quality_status, sizeof(out->quality_status), "DEGRADED");
    }

    const double bh_start = prices[begin];
    size_t bh_end_idx = begin + (size_t)total;
    if (bh_end_idx > n - 1) bh_end_idx = n - 1;
    const double bh_return = (prices[bh_end_idx] - bh_start) / bh_start * 100.0;
    const double strategy_return = (equity - 10000.0) / 10000.0 * 100.0;
    out->strategy_cumulative_return_pct = py_round(strategy_return, 100.0);
    out->buy_and_hold_return_pct = py_round(bh_return, 100.0);
    out->alpha_over_benchmark_pct = py_round(strategy_return - bh_return, 100.0);
    out->equity_points = total + 1;
    out->final_equity = py_round(equity, 100.0);
    free(prices);
    return 0;
}
