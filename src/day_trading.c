#include "quantcore/day_trading.h"

#include <ctype.h>
#include <math.h>
#include <openssl/sha.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static double py_round(double x, double scale) {
    if (!isfinite(x)) return x;
    return rint(x * scale) / scale;
}

/* ---------- Wilder indicators ---------- */

int qc_wilder_rsi(const double *closes, size_t n, int window, double *out) {
    if (closes == NULL || out == NULL || window < 1) return -1;
    for (size_t i = 0; i < n; ++i) out[i] = NAN;
    if (n < 2) return 0;
    const double alpha = 1.0 / (double)window;
    const double beta = 1.0 - alpha;
    /* pandas' `delta.where(delta > 0, 0)` turns the first NaN delta into 0,
     * so the first observation counts toward min_periods=window and the first
     * non-NaN RSI is at index window - 1. */
    double gain_num = 0.0, loss_num = 0.0, denom = 1.0;
    for (size_t j = 0; j + 1 < n; ++j) {
        const double delta = closes[j + 1] - closes[j];
        const double g = delta > 0.0 ? delta : 0.0;
        const double l = delta < 0.0 ? -delta : 0.0;
        gain_num = g + beta * gain_num;
        loss_num = l + beta * loss_num;
        denom = 1.0 + beta * denom;
        if (j + 1 >= (size_t)(window - 1)) {
            const double ag = gain_num / denom;
            const double al = loss_num / denom;
            if (al == 0.0) {
                out[j + 1] = (ag == 0.0) ? NAN : 100.0;
            } else {
                const double rs = ag / al;
                out[j + 1] = 100.0 - 100.0 / (1.0 + rs);
            }
        }
    }
    return 0;
}

int qc_wilder_atr(const qc_bar_t *bars, size_t n, int window, double *out) {
    if (bars == NULL || out == NULL || window < 1) return -1;
    for (size_t i = 0; i < n; ++i) out[i] = NAN;
    if (n == 0) return 0;
    const double alpha = 1.0 / (double)window;
    double atr = 0.0;
    for (size_t i = 0; i < n; ++i) {
        double tr = bars[i].high - bars[i].low;
        if (i > 0) {
            const double hc = fabs(bars[i].high - bars[i - 1].close);
            const double lc = fabs(bars[i].low - bars[i - 1].close);
            if (hc > tr) tr = hc;
            if (lc > tr) tr = lc;
        }
        if (i == 0) atr = tr;
        else atr = (1.0 - alpha) * atr + alpha * tr;
        if (i + 1 >= (size_t)window) out[i] = atr;
    }
    return 0;
}

/* ---------- Stable synthetic intraday bars ---------- */

typedef struct {
    uint64_t s;
} rng_t;

static uint64_t rng_next(rng_t *r) {
    uint64_t x = r->s;
    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    r->s = x;
    return x * 2685821657736338717ULL;
}

static double rng_unit(rng_t *r) {
    return (double)(rng_next(r) >> 11) * (1.0 / 9007199254740992.0);
}

static double rng_normal(rng_t *r) {
    double u1 = rng_unit(r);
    double u2 = rng_unit(r);
    if (u1 < 1e-12) u1 = 1e-12;
    return sqrt(-2.0 * log(u1)) * cos(6.283185307179586 * u2);
}

static int step_minutes(const char *interval) {
    if (interval == NULL) return 5;
    if (strcmp(interval, "1m") == 0) return 1;
    if (strcmp(interval, "5m") == 0) return 5;
    if (interval == NULL) return 5;
    if (strcmp(interval, "15m") == 0) return 15;
    if (strcmp(interval, "30m") == 0) return 30;
    if (strcmp(interval, "1h") == 0) return 60;
    return 5;
}

static int period_days(const char *period) {
    if (period != NULL && strstr(period, "5d") != NULL) return 5;
    if (period != NULL && strstr(period, "2d") != NULL) return 2;
    return 1;
}

static uint64_t symbol_seed(const char *symbol) {
    char up[QC_MAX_SYMBOL];
    size_t i = 0;
    for (; symbol != NULL && symbol[i] != '\0' && i + 1 < sizeof(up); ++i)
        up[i] = (char)toupper((unsigned char)symbol[i]);
    up[i] = '\0';
    unsigned char digest[SHA256_DIGEST_LENGTH];
    SHA256((const unsigned char *)up, strlen(up), digest);
    return ((uint64_t)digest[0] << 24) | ((uint64_t)digest[1] << 16) |
           ((uint64_t)digest[2] << 8) | (uint64_t)digest[3];
}

int qc_intraday_generate(const char *symbol, const char *interval, const char *period,
                         qc_bar_t *out, size_t cap, size_t *n_out) {
    if (symbol == NULL || out == NULL || n_out == NULL) return -1;
    *n_out = 0;
    const int step = step_minutes(interval);
    const int days = period_days(period);
    const int bars_per_day = 390 / step;
    const int total = bars_per_day * days;
    if (total <= 0 || (size_t)total > cap) return -1;

    rng_t rng;
    rng.s = symbol_seed(symbol);
    if (rng.s == 0) rng.s = 0x9E3779B97F4A7C15ULL;

    double *prices = calloc((size_t)total, sizeof(double));
    if (prices == NULL) return -1;
    const double base = 150.0 + (double)(rng_next(&rng) % 100);
    prices[0] = base;
    for (int i = 1; i < total; ++i) {
        const double t_cur = total > 1 ? sin(3.0 * 3.141592653589793 * (double)i / (double)(total - 1)) : 0.0;
        const double t_prev = total > 1 ? sin(3.0 * 3.141592653589793 * (double)(i - 1) / (double)(total - 1)) : 0.0;
        const double trend_diff = (t_cur - t_prev) * base * 0.05;
        prices[i] = prices[i - 1] + rng_normal(&rng) * base * 0.002 + trend_diff;
    }
    /* Timestamps: weekdays ending near today (UTC), 09:30 start. */
    const time_t now = time(NULL);
    struct tm tmv;
    gmtime_r(&now, &tmv);
    const time_t today_midnight = (time_t)(now - (tmv.tm_hour * 3600 + tmv.tm_min * 60 + tmv.tm_sec));
    time_t day_midnight = today_midnight - (time_t)((int)(days * 1.5) * 86400);
    size_t idx = 0;
    while (idx < (size_t)total) {
        struct tm dm;
        gmtime_r(&day_midnight, &dm);
        if (dm.tm_wday != 0 && dm.tm_wday != 6) {
            for (int m = 0; m < bars_per_day && idx < (size_t)total; ++m) {
                const time_t bar_ts = day_midnight + (time_t)(9 * 3600 + 30 * 60 + m * step * 60);
                const double close = prices[idx] + rng_normal(&rng) * base * 0.001;
                const double op = prices[idx];
                const double hi = fmax(op, close) + fabs(rng_normal(&rng) * base * 0.002);
                const double lo = fmin(op, close) - fabs(rng_normal(&rng) * base * 0.002);
                const double vol = (double)(1000 + (int)(rng_next(&rng) % 4000)) *
                                   (1.0 + fabs(sin(2.0 * 3.141592653589793 * (double)days *
                                                  (double)idx / (double)(total > 1 ? total - 1 : 1))));
                out[idx].timestamp_ns = (int64_t)bar_ts * 1000000000LL;
                out[idx].open = op;
                out[idx].high = hi;
                out[idx].low = lo;
                out[idx].close = close;
                out[idx].volume = vol;
                ++idx;
            }
        }
        day_midnight += 86400;
    }
    free(prices);
    *n_out = idx;
    return 0;
}

/* ---------- Helpers ---------- */

static const char *safe_str(const char *s) { return s != NULL ? s : ""; }

static void format_ts(int64_t ts_ns, const char *fmt, char *out, size_t cap) {
    const time_t t = (time_t)(ts_ns / 1000000000LL);
    struct tm tm;
    gmtime_r(&t, &tm);
    strftime(out, cap, fmt, &tm);
}

static void json_string_or_null(qc_sb_t *sb, const char *s) {
    if (s == NULL) qc_sb_append(sb, "null");
    else qc_sb_append_json_string(sb, s);
}

/* ---------- Intraday analysis ---------- */

int qc_intraday_analyze_json(const char *symbol, const char *interval, const char *period,
                             const char *macro_regime, int apply_macro_gate, qc_sb_t *out) {
    if (symbol == NULL || out == NULL) return -1;
    if (interval == NULL) interval = "5m";
    if (period == NULL) period = "5d";
    qc_bar_t *bars = calloc(QC_INTRADAY_MAX_BARS, sizeof(qc_bar_t));
    size_t n = 0;
    if (bars == NULL) return -1;
    if (qc_intraday_generate(symbol, interval, period, bars, QC_INTRADAY_MAX_BARS, &n) != 0 || n < 10) {
        free(bars);
        qc_sb_append(out, "{\"error\":\"No data\"}");
        return 0;
    }
    char (*dates)[20] = calloc(n, 20);
    char (*days)[11] = calloc(n, 11);
    double *closes = calloc(n, sizeof(double));
    double *vwap = calloc(n, sizeof(double));
    double *rsi = calloc(n, sizeof(double));
    double *rvol = calloc(n, sizeof(double));
    double *gap = calloc(n, sizeof(double));
    double *dev = calloc(n, sizeof(double));
    double *vstd = calloc(n, sizeof(double));
    double *up1 = calloc(n, sizeof(double));
    double *dn1 = calloc(n, sizeof(double));
    double *up2 = calloc(n, sizeof(double));
    double *dn2 = calloc(n, sizeof(double));
    if (dates == NULL || days == NULL || closes == NULL || vwap == NULL || rsi == NULL ||
        rvol == NULL || gap == NULL || dev == NULL || vstd == NULL || up1 == NULL || dn1 == NULL ||
        up2 == NULL || dn2 == NULL) {
        free(bars); free(dates); free(days); free(closes); free(vwap); free(rsi); free(rvol);
        free(gap); free(dev); free(vstd); free(up1); free(dn1); free(up2); free(dn2);
        return -1;
    }
    for (size_t i = 0; i < n; ++i) {
        format_ts(bars[i].timestamp_ns, "%Y-%m-%d %H:%M", dates[i], 20);
        format_ts(bars[i].timestamp_ns, "%Y-%m-%d", days[i], 11);
        closes[i] = bars[i].close;
    }
    /* Session VWAP (reset each day). */
    double cum_pv = 0.0, cum_v = 0.0;
    for (size_t i = 0; i < n; ++i) {
        if (i == 0 || strcmp(days[i], days[i - 1]) != 0) { cum_pv = 0.0; cum_v = 0.0; }
        const double tp = (bars[i].high + bars[i].low + bars[i].close) / 3.0;
        cum_pv += tp * bars[i].volume;
        cum_v += bars[i].volume;
        vwap[i] = cum_v > 0.0 ? cum_pv / cum_v : bars[i].close;
    }
    /* RSI. */
    qc_wilder_rsi(closes, n, 14, rsi);
    /* RVOL = volume / rolling mean 20, clip 0.1..10, NaN -> 1.0. */
    for (size_t i = 0; i < n; ++i) {
        if (i < 19) {
            rvol[i] = 1.0;
        } else {
            double sum = 0.0;
            for (size_t k = i - 19; k <= i; ++k) sum += bars[k].volume;
            double ma = sum / 20.0;
            if (ma == 0.0) ma = 1e-9;
            double x = bars[i].volume / ma;
            if (x < 0.1) x = 0.1;
            if (x > 10.0) x = 10.0;
            rvol[i] = isfinite(x) ? x : 1.0;
        }
    }
    /* Session gap %: (session open - previous session close) / previous close * 100. */
    for (size_t i = 0; i < n;) {
        size_t j = i;
        while (j + 1 < n && strcmp(days[j + 1], days[i]) == 0) ++j;
        double g = 0.0;
        if (i > 0) {
            const double prev_close = bars[i - 1].close;
            if (prev_close != 0.0) g = (bars[i].open - prev_close) / prev_close * 100.0;
        }
        for (size_t k = i; k <= j; ++k) gap[k] = g;
        i = j + 1;
    }
    /* VWAP standard deviation bands: rolling(20).std() ddof=1 on (close-vwap), bfill. */
    for (size_t i = 0; i < n; ++i) dev[i] = closes[i] - vwap[i];
    double first_valid = NAN;
    for (size_t i = 0; i < n; ++i) {
        if (i >= 19) {
            double mean = 0.0;
            for (size_t k = i - 19; k <= i; ++k) mean += dev[k];
            mean /= 20.0;
            double var = 0.0;
            for (size_t k = i - 19; k <= i; ++k) {
                const double d = dev[k] - mean;
                var += d * d;
            }
            double sd = sqrt(var / 19.0);
            if (!isfinite(sd)) sd = NAN;
            if (sd == 0.0) sd = 1e-9;
            vstd[i] = sd;
            if (isfinite(first_valid) == 0 && isfinite(sd)) first_valid = sd;
        }
    }
    for (size_t i = 0; i < n; ++i) {
        if (isnan(vstd[i])) vstd[i] = first_valid;
        const double sd = vstd[i];
        up1[i] = vwap[i] + sd;
        dn1[i] = vwap[i] - sd;
        up2[i] = vwap[i] + 2.0 * sd;
        dn2[i] = vwap[i] - 2.0 * sd;
    }
    /* Last session slice. */
    size_t last_start = n;
    while (last_start > 0 && strcmp(days[last_start - 1], days[n - 1]) == 0) --last_start;
    const size_t last_len = n - last_start;
    /* POC: 24 bins on the last session. */
    double poc = bars[n - 1].close;
    if (last_len >= 10) {
        double minp = closes[last_start], maxp = closes[last_start];
        for (size_t k = last_start + 1; k < n; ++k) {
            if (closes[k] < minp) minp = closes[k];
            if (closes[k] > maxp) maxp = closes[k];
        }
        if (minp != maxp) {
            double bin_vol[24];
            memset(bin_vol, 0, sizeof(bin_vol));
            const double width = (maxp - minp) / 24.0;
            for (size_t k = last_start; k < n; ++k) {
                int b = (int)floor((closes[k] - minp) / width);
                if (b < 0) b = 0;
                if (b > 23) b = 23;
                bin_vol[b] += bars[k].volume;
            }
            int best = 0;
            for (int b = 1; b < 24; ++b) if (bin_vol[b] > bin_vol[best]) best = b;
            poc = minp + ((double)best + 0.5) * width;
        } else {
            poc = minp;
        }
    }
    /* ORB: first N bars of the last session. */
    int orb_needed = 6;
    if (strcmp(interval, "1m") == 0) orb_needed = 30;
    else if (strcmp(interval, "5m") == 0) orb_needed = 6;
    else if (strcmp(interval, "15m") == 0) orb_needed = 2;
    else if (strcmp(interval, "30m") == 0 || strcmp(interval, "1h") == 0) orb_needed = 1;
    double orb_high, orb_low;
    if (last_len >= 2) {
        size_t need = (size_t)orb_needed < last_len ? (size_t)orb_needed : last_len;
        orb_high = bars[last_start].high;
        orb_low = bars[last_start].low;
        for (size_t k = last_start + 1; k < last_start + need; ++k) {
            if (bars[k].high > orb_high) orb_high = bars[k].high;
            if (bars[k].low < orb_low) orb_low = bars[k].low;
        }
    } else {
        const size_t nb = n < 30 ? n : 30;
        orb_high = bars[0].high;
        orb_low = bars[0].low;
        for (size_t k = 1; k < nb; ++k) {
            if (bars[k].high > orb_high) orb_high = bars[k].high;
            if (bars[k].low < orb_low) orb_low = bars[k].low;
        }
    }
    const double last_close = bars[n - 1].close;
    const double prev_close = n > 1 ? bars[n - 2].close : last_close;
    const double last_vwap = vwap[n - 1];
    const double last_rsi = isfinite(rsi[n - 1]) ? rsi[n - 1] : 50.0;
    const double last_rvol = rvol[n - 1];
    const double last_gap = gap[n - 1];
    /* Delta imbalance over the last 20 bars: (buy_vol - sell_vol) / total_vol. */
    double delta_sum = 0.0, vol_sum = 0.0;
    for (size_t k = (n > 20 ? n - 20 : 0); k < n; ++k) {
        delta_sum += (bars[k].close >= bars[k].open ? 1.0 : -1.0) * bars[k].volume;
        vol_sum += bars[k].volume;
    }
    double last_delta = vol_sum > 0.0 ? delta_sum / vol_sum : 0.0;
    if (last_delta > 1.0) last_delta = 1.0;
    if (last_delta < -1.0) last_delta = -1.0;

    /* Signals. */
    typedef struct {
        char type[40];
        char msg[160];
        char color[12];
        int has_extra;
        char extra_name[8];
        double extra_val;
    } sig_t;
    sig_t sigs[12];
    int nsig = 0;
#define ADD_SIG(t, m, c) do { snprintf(sigs[nsig].type, sizeof(sigs[nsig].type), "%s", t); \
    snprintf(sigs[nsig].msg, sizeof(sigs[nsig].msg), "%s", m); \
    snprintf(sigs[nsig].color, sizeof(sigs[nsig].color), "%s", c); \
    sigs[nsig].has_extra = 0; ++nsig; } while (0)

    if (last_close > orb_high && prev_close <= orb_high) {
        char msg[160];
        if (last_rvol >= 1.5) {
            snprintf(msg, sizeof(msg), "Bullish ORB Breakout (RVOL %.1fx)", last_rvol);
            ADD_SIG("ORB_BREAKOUT_UP", msg, "green");
        } else {
            snprintf(msg, sizeof(msg), "ORB Breakout but weak volume (RVOL %.1fx) - caution", last_rvol);
            ADD_SIG("ORB_BREAKOUT_UP_WEAK", msg, "yellow");
        }
        sigs[nsig - 1].has_extra = 1;
        snprintf(sigs[nsig - 1].extra_name, sizeof(sigs[nsig - 1].extra_name), "rvol");
        sigs[nsig - 1].extra_val = last_rvol;
    }
    if (last_close < orb_low && prev_close >= orb_low) {
        char msg[160];
        if (last_rvol >= 1.5) {
            snprintf(msg, sizeof(msg), "Bearish ORB Breakout (RVOL %.1fx)", last_rvol);
            ADD_SIG("ORB_BREAKOUT_DOWN", msg, "red");
        } else {
            snprintf(msg, sizeof(msg), "ORB Breakdown weak volume (RVOL %.1fx) - caution", last_rvol);
            ADD_SIG("ORB_BREAKOUT_DOWN_WEAK", msg, "yellow");
        }
        sigs[nsig - 1].has_extra = 1;
        snprintf(sigs[nsig - 1].extra_name, sizeof(sigs[nsig - 1].extra_name), "rvol");
        sigs[nsig - 1].extra_val = last_rvol;
    }
    if (last_rsi < 30.0) ADD_SIG("RSI_OVERSOLD", "RSI Oversold (<30)", "green");
    if (last_rsi > 70.0) ADD_SIG("RSI_OVERBOUGHT", "RSI Overbought (>70)", "red");
    if (last_close > last_vwap && prev_close <= last_vwap) ADD_SIG("VWAP_CROSS_UP", "Bullish VWAP Cross", "green");
    if (last_close < last_vwap && prev_close >= last_vwap) ADD_SIG("VWAP_CROSS_DOWN", "Bearish VWAP Cross", "red");
    if (fabs(last_gap) >= 1.0 && last_rvol >= 1.5) {
        char msg[160];
        if (last_gap > 0.0 && last_close > last_vwap) {
            snprintf(msg, sizeof(msg), "Gap Up %.1f%% + Above VWAP (drive)", last_gap);
            ADD_SIG("GAP_UP_DRIVE", msg, "green");
            sigs[nsig - 1].has_extra = 1;
            snprintf(sigs[nsig - 1].extra_name, sizeof(sigs[nsig - 1].extra_name), "gap");
            sigs[nsig - 1].extra_val = last_gap;
        } else if (last_gap < 0.0 && last_close < last_vwap) {
            snprintf(msg, sizeof(msg), "Gap Down %.1f%% + Below VWAP (drive)", last_gap);
            ADD_SIG("GAP_DOWN_DRIVE", msg, "red");
            sigs[nsig - 1].has_extra = 1;
            snprintf(sigs[nsig - 1].extra_name, sizeof(sigs[nsig - 1].extra_name), "gap");
            sigs[nsig - 1].extra_val = last_gap;
        }
    }
    if (last_close > up2[n - 1]) ADD_SIG("VWAP_STRETCH_UP", "Price > VWAP +2\xCF\x83 (stretched, mean-revert risk)", "yellow");
    if (last_close < dn2[n - 1]) ADD_SIG("VWAP_STRETCH_DOWN", "Price < VWAP -2\xCF\x83 (stretched)", "yellow");
    if (last_delta > 0.3 && last_close > last_vwap) {
        char msg[160];
        snprintf(msg, sizeof(msg), "Delta confirms longs (%.2f)", last_delta);
        ADD_SIG("DELTA_CONFIRM_LONG", msg, "green");
    } else if (last_delta < -0.3 && last_close < last_vwap) {
        char msg[160];
        snprintf(msg, sizeof(msg), "Delta confirms shorts (%.2f)", last_delta);
        ADD_SIG("DELTA_CONFIRM_SHORT", msg, "red");
    }
#undef ADD_SIG

    /* Macro gate. */
    char gate_note[160];
    int has_gate_note = 0;
    sig_t filtered[12];
    int nfilt = 0;
    const char *regime = (apply_macro_gate && macro_regime != NULL && macro_regime[0] != '\0' && strcmp(macro_regime, "UNKNOWN") != 0) ? macro_regime : NULL;
    for (int s = 0; s < nsig; ++s) {
        sig_t cur = sigs[s];
        if (regime != NULL && strcmp(regime, "RISK-OFF") == 0) {
            const int is_long = strstr(cur.type, "BREAKOUT_UP") || strstr(cur.type, "GAP_UP") ||
                                strstr(cur.type, "DELTA_CONFIRM_LONG") || strstr(cur.type, "VWAP_CROSS_UP") ||
                                strstr(cur.type, "RSI_OVERSOLD");
            if (is_long) {
                if (last_rvol < 2.0 || last_rsi < 60.0) continue;
                strncat(cur.msg, " [RISK-OFF gated - high conviction only]",
                        sizeof(cur.msg) - strlen(cur.msg) - 1);
                snprintf(cur.color, sizeof(cur.color), "yellow");
            }
            filtered[nfilt++] = cur;
            snprintf(gate_note, sizeof(gate_note), "RISK-OFF: longs gated (RVOL>2.0 & RSI>60 required)");
            has_gate_note = 1;
        } else if (regime != NULL && strcmp(regime, "STAGFLATION") == 0) {
            if (strstr(cur.type, "BREAKOUT") != NULL || strstr(cur.type, "GAP") != NULL) continue;
            filtered[nfilt++] = cur;
            snprintf(gate_note, sizeof(gate_note), "STAGFLATION: breakouts suppressed, reversion only");
            has_gate_note = 1;
        } else {
            filtered[nfilt++] = cur;
        }
    }

    /* Emit JSON. */
    qc_sb_append(out, "{");
    qc_sb_append(out, "\"symbol\":");
    qc_sb_append_json_string(out, symbol);
    qc_sb_append(out, ",\"dates\":[");
    for (size_t i = 0; i < n; ++i) {
        if (i) qc_sb_append(out, ",");
        qc_sb_append_json_string(out, dates[i]);
    }
    qc_sb_append(out, "],\"data_source\":\"synthetic\"");
#define APPEND_ARRAY(name, arr) do { \
    qc_sb_append(out, ",\"" name "\":["); \
    for (size_t _i = 0; _i < n; ++_i) { if (_i) qc_sb_append(out, ","); qc_sb_append_json_number(out, (arr)[_i]); } \
    qc_sb_append(out, "]"); } while (0)
    qc_sb_append(out, ",\"open\":[");
    for (size_t i = 0; i < n; ++i) { if (i) qc_sb_append(out, ","); qc_sb_append_json_number(out, bars[i].open); }
    qc_sb_append(out, "],\"high\":[");
    for (size_t i = 0; i < n; ++i) { if (i) qc_sb_append(out, ","); qc_sb_append_json_number(out, bars[i].high); }
    qc_sb_append(out, "],\"low\":[");
    for (size_t i = 0; i < n; ++i) { if (i) qc_sb_append(out, ","); qc_sb_append_json_number(out, bars[i].low); }
    qc_sb_append(out, "],\"close\":[");
    for (size_t i = 0; i < n; ++i) { if (i) qc_sb_append(out, ","); qc_sb_append_json_number(out, bars[i].close); }
    qc_sb_append(out, "]");
    APPEND_ARRAY("vwap", vwap);
    APPEND_ARRAY("rsi", rsi);
    qc_sb_appendf(out, ",\"orb_high\":%s", "");
    qc_sb_append_json_number(out, orb_high);
    qc_sb_append(out, ",\"orb_low\":");
    qc_sb_append_json_number(out, orb_low);
    qc_sb_append(out, ",\"signals\":[");
    for (int s = 0; s < nfilt; ++s) {
        if (s) qc_sb_append(out, ",");
        qc_sb_append(out, "{\"type\":");
        qc_sb_append_json_string(out, filtered[s].type);
        qc_sb_append(out, ",\"msg\":");
        qc_sb_append_json_string(out, filtered[s].msg);
        qc_sb_append(out, ",\"color\":");
        qc_sb_append_json_string(out, filtered[s].color);
        if (filtered[s].has_extra) {
            qc_sb_append(out, ",\"");
            qc_sb_append(out, filtered[s].extra_name);
            qc_sb_append(out, "\":");
            qc_sb_append_json_number(out, filtered[s].extra_val);
        }
        qc_sb_append(out, "}");
    }
    qc_sb_append(out, "],\"last_rsi\":");
    qc_sb_append_json_number(out, last_rsi);
    qc_sb_append(out, ",\"last_close\":");
    qc_sb_append_json_number(out, last_close);
    qc_sb_append(out, ",\"last_rvol\":");
    qc_sb_append_json_number(out, last_rvol);
    qc_sb_append(out, ",\"last_gap_pct\":");
    qc_sb_append_json_number(out, last_gap);
    qc_sb_append(out, ",\"last_delta_imb\":");
    qc_sb_append_json_number(out, last_delta);
    qc_sb_append(out, ",\"poc\":");
    qc_sb_append_json_number(out, poc);
    qc_sb_append(out, ",\"vwap_up1\":");
    qc_sb_append_json_number(out, up1[n - 1]);
    qc_sb_append(out, ",\"vwap_dn1\":");
    qc_sb_append_json_number(out, dn1[n - 1]);
    qc_sb_append(out, ",\"vwap_up2\":");
    qc_sb_append_json_number(out, up2[n - 1]);
    qc_sb_append(out, ",\"vwap_dn2\":");
    qc_sb_append_json_number(out, dn2[n - 1]);
    APPEND_ARRAY("rvol_series", rvol);
#undef APPEND_ARRAY
    qc_sb_append(out, ",\"gap_pct\":");
    qc_sb_append_json_number(out, last_gap);
    qc_sb_append(out, ",\"macro_regime\":");
    json_string_or_null(out, macro_regime != NULL && macro_regime[0] != '\0' ? macro_regime : NULL);
    qc_sb_append(out, ",\"macro_gate_note\":");
    json_string_or_null(out, has_gate_note ? gate_note : NULL);
    qc_sb_append(out, "}");

    free(bars); free(dates); free(days); free(closes); free(vwap); free(rsi); free(rvol);
    free(gap); free(dev); free(vstd); free(up1); free(dn1); free(up2); free(dn2);
    return 0;
}

/* ---------- Tactical scanner (IntradaySignalEngine.scan_universe) ---------- */

int qc_tactical_scan_json(const char *symbols_csv, const char *macro_regime, qc_sb_t *out) {
    if (symbols_csv == NULL || out == NULL) return -1;
    const int regime_risk_off = macro_regime != NULL && strcmp(macro_regime, "RISK-OFF") == 0;
    const int regime_stag = macro_regime != NULL && strcmp(macro_regime, "STAGFLATION") == 0;
    qc_sb_t alerts;
    qc_sb_init(&alerts);
    qc_sb_append(&alerts, "[");
    int n_alerts = 0, scanned = 0;
    char list[1024];
    snprintf(list, sizeof(list), "%s", symbols_csv);
    char *saveptr = NULL;
    for (char *tok = strtok_r(list, ",", &saveptr); tok != NULL; tok = strtok_r(NULL, ",", &saveptr)) {
        while (*tok == ' ') ++tok;
        char *end = tok + strlen(tok);
        while (end > tok && (end[-1] == ' ' || end[-1] == '\r' || end[-1] == '\n')) *--end = '\0';
        if (*tok == '\0') continue;
        ++scanned;
        qc_bar_t *bars = calloc(QC_INTRADAY_MAX_BARS, sizeof(qc_bar_t));
        if (bars == NULL) continue;
        size_t total = 0;
        if (qc_intraday_generate(tok, "5m", "5d", bars, QC_INTRADAY_MAX_BARS, &total) != 0) {
            free(bars);
            continue;
        }
        /* Tail 60 bars (like fetch_bars lookback=60). */
        if (total > 60) {
            memmove(bars, bars + (total - 60), 60 * sizeof(qc_bar_t));
            total = 60;
        }
        if (total < 21) { free(bars); continue; }
        const size_t n = total;
        double *closes = calloc(n, sizeof(double));
        double *rsi = calloc(n, sizeof(double));
        double *atr = calloc(n, sizeof(double));
        if (closes == NULL || rsi == NULL || atr == NULL) {
            free(closes); free(rsi); free(atr); free(bars);
            continue;
        }
        for (size_t i = 0; i < n; ++i) closes[i] = bars[i].close;
        qc_wilder_rsi(closes, n, 14, rsi);
        qc_wilder_atr(bars, n, 14, atr);
        const double last_rsi = rsi[n - 1];
        const double last_atr = atr[n - 1];
        double vol_ma = 0.0;
        for (size_t k = n - 20; k < n; ++k) vol_ma += bars[k].volume;
        vol_ma /= 20.0;
        if (!isfinite(last_rsi) || !isfinite(last_atr) || last_atr == 0.0 || !isfinite(vol_ma) || vol_ma == 0.0) {
            free(closes); free(rsi); free(atr); free(bars);
            continue;
        }
        const double cur_vol = bars[n - 1].volume;
        double rvol = cur_vol / vol_ma;
        if (rvol < 0.1) rvol = 0.1;
        if (rvol > 10.0) rvol = 10.0;
        const double prev_close = bars[n - 2].close;
        const double cur_open = bars[n - 1].open;
        const double gap_pct = prev_close > 0.0 ? (cur_open - prev_close) / prev_close * 100.0 : 0.0;
        double high_20 = bars[n - 21].high, low_20 = bars[n - 21].low;
        for (size_t k = n - 20; k < n - 1; ++k) {
            if (bars[k].high > high_20) high_20 = bars[k].high;
            if (bars[k].low < low_20) low_20 = bars[k].low;
        }
        double buys = 0.0, sells = 0.0;
        for (size_t k = n - 20; k < n; ++k) {
            if (bars[k].close >= bars[k].open) buys += bars[k].volume;
            else sells += bars[k].volume;
        }
        const double delta_imb = (buys + sells) > 0.0 ? (buys - sells) / (buys + sells) : 0.0;
        const double current = bars[n - 1].close;
        char type[48] = "";
        double level = high_20;
        const char *color = NULL;
        const char *action = NULL;
        if (fabs(gap_pct) >= 1.0 && rvol >= 1.5) {
            if (gap_pct > 0.0 && current > high_20 && last_rsi > 50.0) {
                snprintf(type, sizeof(type), "GAP UP + DRIVE");
                level = high_20; color = "green"; action = "LONG";
            } else if (gap_pct < 0.0 && current < low_20 && last_rsi < 50.0) {
                snprintf(type, sizeof(type), "GAP DOWN + DRIVE");
                level = low_20; color = "red"; action = "SHORT";
            }
        }
        if (type[0] == '\0') {
            if (current > high_20 && rvol >= 1.5 && last_rsi > 55.0 && delta_imb > 0.1) {
                snprintf(type, sizeof(type), "BREAKOUT BUY");
                level = high_20; color = "green"; action = "LONG";
            } else if (current < low_20 && rvol >= 1.5 && last_rsi < 45.0 && delta_imb < -0.1) {
                snprintf(type, sizeof(type), "BREAKDOWN SELL");
                level = low_20; color = "red"; action = "SHORT";
            } else if (last_rsi > 75.0 && current < prev_close) {
                snprintf(type, sizeof(type), "FADE (OVERBOUGHT)");
                level = high_20; color = "yellow"; action = "SHORT";
            } else if (last_rsi < 25.0 && current > prev_close) {
                snprintf(type, sizeof(type), "FADE (OVERSOLD)");
                level = low_20; color = "yellow"; action = "LONG";
            }
        }
        if (type[0] != '\0') {
            int skip = 0;
            if (regime_risk_off && strcmp(action, "LONG") == 0) {
                if (rvol < 2.0 || last_rsi < 60.0) skip = 1;
                else {
                    strncat(type, " [RISK-OFF gated]", sizeof(type) - strlen(type) - 1);
                    color = "yellow";
                }
            }
            if (regime_stag && (strstr(type, "BREAKOUT") != NULL || strstr(type, "GAP") != NULL)) skip = 1;
            if (!skip) {
                if (n_alerts > 0) qc_sb_append(&alerts, ",");
                qc_sb_append(&alerts, "{\"symbol\":");
                qc_sb_append_json_string(&alerts, tok);
                qc_sb_append(&alerts, ",\"type\":");
                qc_sb_append_json_string(&alerts, type);
                qc_sb_append(&alerts, ",\"price\":");
                qc_sb_append_json_number(&alerts, py_round(current, 100.0));
                qc_sb_append(&alerts, ",\"level\":");
                qc_sb_append_json_number(&alerts, py_round(level, 100.0));
                qc_sb_append(&alerts, ",\"rsi\":");
                qc_sb_append_json_number(&alerts, py_round(last_rsi, 10.0));
                qc_sb_append(&alerts, ",\"atr\":");
                qc_sb_append_json_number(&alerts, py_round(last_atr, 100.0));
                qc_sb_append(&alerts, ",\"vol_ratio\":");
                qc_sb_append_json_number(&alerts, py_round(rvol, 100.0));
                qc_sb_append(&alerts, ",\"gap_pct\":");
                qc_sb_append_json_number(&alerts, py_round(gap_pct, 100.0));
                qc_sb_append(&alerts, ",\"delta_imb\":");
                qc_sb_append_json_number(&alerts, py_round(delta_imb, 1000.0));
                qc_sb_append(&alerts, ",\"color\":");
                qc_sb_append_json_string(&alerts, color);
                qc_sb_append(&alerts, ",\"action\":");
                qc_sb_append_json_string(&alerts, action);
                qc_sb_append(&alerts, "}");
                ++n_alerts;
            }
        }
        free(closes); free(rsi); free(atr); free(bars);
    }
    qc_sb_append(&alerts, "]");
    qc_sb_append(out, "{\"alerts\":");
    qc_sb_append(out, qc_sb_cstr(&alerts));
    qc_sb_appendf(out, ",\"timestamp\":%ld,\"scanned\":%d}", (long)time(NULL), scanned);
    qc_sb_free(&alerts);
    return 0;
}

/* ---------- ORB intraday backtest ---------- */

int qc_intraday_orb_backtest_json(const char *symbol, const char *interval, qc_sb_t *out) {
    if (symbol == NULL || out == NULL) return -1;
    if (interval == NULL) interval = "5m";
    qc_bar_t *bars = calloc(QC_INTRADAY_MAX_BARS, sizeof(qc_bar_t));
    if (bars == NULL) return -1;
    size_t n = 0;
    if (qc_intraday_generate(symbol, interval, "5d", bars, QC_INTRADAY_MAX_BARS, &n) != 0 || n == 0) {
        free(bars);
        qc_sb_append(out, "{\"error\":\"No intraday data available.\"}");
        return 0;
    }
    typedef struct {
        char date[12];
        char direction[8];
        double entry, exit, pnl;
    } trade_t;
    trade_t trades[64];
    int ntrades = 0;
    double equity[65];
    int nequity = 0;
    equity[nequity++] = 10000.0;
    int orb_minutes = 30;
    char (*days)[11] = calloc(n, 11);
    if (days == NULL) { free(bars); return -1; }
    for (size_t i = 0; i < n; ++i) format_ts(bars[i].timestamp_ns, "%Y-%m-%d", days[i], 11);
    for (size_t i = 0; i < n;) {
        size_t j = i;
        while (j + 1 < n && strcmp(days[j + 1], days[i]) == 0) ++j;
        /* Regular hours filter: hour 9..15 (UTC of synthetic 09:30+ bars). */
        size_t g_idx[512];
        int ng = 0;
        for (size_t k = i; k <= j && ng < 512; ++k) {
            const time_t t = (time_t)(bars[k].timestamp_ns / 1000000000LL);
            struct tm tm;
            gmtime_r(&t, &tm);
            if (tm.tm_hour >= 9 && tm.tm_hour < 16) g_idx[ng++] = k;
        }
        if (ng >= orb_minutes + 5) {
            double orb_high = bars[g_idx[0]].high, orb_low = bars[g_idx[0]].low;
            for (int k = 1; k < orb_minutes; ++k) {
                if (bars[g_idx[k]].high > orb_high) orb_high = bars[g_idx[k]].high;
                if (bars[g_idx[k]].low < orb_low) orb_low = bars[g_idx[k]].low;
            }
            int has_entry = 0;
            double entry = 0.0, pnl = 0.0, exit_p = 0.0;
            int dir = 0; /* 1 long, -1 short */
            for (int k = orb_minutes; k < ng; ++k) {
                const double c = bars[g_idx[k]].close;
                if (!has_entry) {
                    if (c > orb_high) { entry = c; dir = 1; has_entry = 1; }
                    else if (c < orb_low) { entry = c; dir = -1; has_entry = 1; }
                } else {
                    exit_p = c;
                    pnl = dir == 1 ? (exit_p - entry) * 10.0 : (entry - exit_p) * 10.0;
                    if (ntrades < 64) {
                        snprintf(trades[ntrades].date, sizeof(trades[ntrades].date), "%s", days[i]);
                        snprintf(trades[ntrades].direction, sizeof(trades[ntrades].direction), "%s",
                                 dir == 1 ? "LONG" : "SHORT");
                        trades[ntrades].entry = entry;
                        trades[ntrades].exit = exit_p;
                        trades[ntrades].pnl = pnl;
                        ++ntrades;
                    }
                    if (nequity < 65) equity[nequity] = equity[nequity - 1] + pnl;
                    else equity[64] += pnl;
                    if (nequity < 65) ++nequity;
                    break;
                }
            }
        }
        i = j + 1;
    }
    free(days);
    free(bars);
    if (ntrades == 0) {
        qc_sb_append(out, "{\"error\":\"No ORB setups triggered in the selected period.\"}");
        return 0;
    }
    int wins = 0;
    double net = 0.0;
    for (int k = 0; k < ntrades; ++k) {
        if (trades[k].pnl > 0.0) ++wins;
        net += trades[k].pnl;
    }
    qc_sb_append(out, "{\"symbol\":");
    qc_sb_append_json_string(out, symbol);
    qc_sb_append(out, ",\"interval\":");
    qc_sb_append_json_string(out, interval);
    qc_sb_appendf(out, ",\"total_trades\":%d,\"win_rate\":", ntrades);
    qc_sb_append_json_number(out, py_round((double)wins / (double)ntrades * 100.0, 10.0));
    qc_sb_append(out, ",\"net_pnl\":");
    qc_sb_append_json_number(out, py_round(net, 100.0));
    qc_sb_append(out, ",\"final_equity\":");
    qc_sb_append_json_number(out, py_round(equity[nequity - 1], 100.0));
    qc_sb_append(out, ",\"equity_curve\":[");
    for (int k = 0; k < nequity; ++k) {
        if (k) qc_sb_append(out, ",");
        qc_sb_append_json_number(out, py_round(equity[k], 100.0));
    }
    qc_sb_append(out, "],\"trades\":[");
    const int first = ntrades > 5 ? ntrades - 5 : 0;
    int first_out = 1;
    for (int k = first; k < ntrades; ++k) {
        if (!first_out) qc_sb_append(out, ",");
        first_out = 0;
        qc_sb_append(out, "{\"date\":");
        qc_sb_append_json_string(out, trades[k].date);
        qc_sb_append(out, ",\"direction\":");
        qc_sb_append_json_string(out, trades[k].direction);
        qc_sb_append(out, ",\"entry\":");
        qc_sb_append_json_number(out, trades[k].entry);
        qc_sb_append(out, ",\"exit\":");
        qc_sb_append_json_number(out, trades[k].exit);
        qc_sb_append(out, ",\"pnl\":");
        qc_sb_append_json_number(out, trades[k].pnl);
        qc_sb_append(out, "}");
    }
    qc_sb_append(out, "]}");
    (void)safe_str;
    return 0;
}
