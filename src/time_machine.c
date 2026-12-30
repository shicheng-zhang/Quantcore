#include "quantcore/time_machine.h"
#include "quantcore/backtester.h"
#include "quantcore/market_data.h"
#include "quantcore/provider.h"
#include "quantcore/validation.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define QC_TM_DAYS 500
#define QC_TM_INITIAL_EQUITY 1000000.0

static const qc_tm_scenario_t SCENARIOS[] = {
    {"2022_crypto_winter", "BTC-USD", "2022-12-31",
     "2022 Crypto Winter (LUNA/FTX contagion)", -50.0},
    {"2020_pandemic", "SPY", "2020-06-30", "2020 Pandemic Flash Crash", -35.0},
    {"baseline", "SPY", NULL, "Baseline: latest 500 SPY trading sessions", -30.0},
};

const qc_tm_scenario_t *qc_tm_scenario(const char *name) {
    if (name == NULL) return NULL;
    for (size_t i = 0; i < sizeof(SCENARIOS) / sizeof(SCENARIOS[0]); ++i) {
        if (strcmp(SCENARIOS[i].name, name) == 0) return &SCENARIOS[i];
    }
    return NULL;
}

static double round_to(double x, double scale) {
    if (!isfinite(x)) return x;
    return rint(x * scale) / scale;
}

static void mkdir_parents(const char *path) {
    if (path == NULL) return;
    char buf[1024];
    const int written = snprintf(buf, sizeof(buf), "%s", path);
    if (written < 0 || (size_t)written >= sizeof(buf)) return;
    char *slash = strrchr(buf, '/');
    if (slash == NULL) return;
    *slash = '\0';
    for (char *p = buf + 1; *p; ++p) {
        if (*p == '/') { *p = '\0'; mkdir(buf, 0755); *p = '/'; }
    }
    mkdir(buf, 0755);
}

static void json_date(int64_t ts_ns, char out[12]) {
    const time_t t = (time_t)(ts_ns / 1000000000LL);
    struct tm tm;
    gmtime_r(&t, &tm);
    strftime(out, 12, "%Y-%m-%d", &tm);
}

static int64_t date_to_ns(const char *date) {
    int y = 0, m = 0, d = 0;
    if (sscanf(date, "%d-%d-%d", &y, &m, &d) != 3) return 0;
    struct tm tm;
    memset(&tm, 0, sizeof(tm));
    tm.tm_year = y - 1900;
    tm.tm_mon = m - 1;
    tm.tm_mday = d;
    return (int64_t)timegm(&tm) * 1000000000LL;
}

static int replay_benchmark(const char *data_dir, const qc_tm_scenario_t *sc,
                            double **rets_out, char (**dates_out)[12], size_t *n_out,
                            char *err, size_t errcap) {
    qc_bar_t *bars = calloc(6000, sizeof(qc_bar_t));
    if (bars == NULL) {
        snprintf(err, errcap, "Out of memory");
        return -1;
    }
    size_t n = 0;
    if (qc_provider_load_symbol(data_dir, sc->symbol, bars, 6000, &n) != 0) {
        snprintf(err, errcap, "No cached market data file for %s", sc->symbol);
        free(bars);
        return -1;
    }
    if (bars[0].timestamp_ns > bars[n - 1].timestamp_ns) {
        for (size_t i = 0; i < n / 2; ++i) {
            qc_bar_t tmp = bars[i];
            bars[i] = bars[n - 1 - i];
            bars[n - 1 - i] = tmp;
        }
    }
    size_t kept = 0;
    int64_t end_ns = sc->end_date != NULL ? date_to_ns(sc->end_date) : 0;
    for (size_t i = 0; i < n; ++i) {
        if (end_ns > 0 && bars[i].timestamp_ns > end_ns) continue;
        bars[kept++] = bars[i];
    }
    if (kept > QC_TM_DAYS + 1) {
        memmove(bars, bars + (kept - (QC_TM_DAYS + 1)), (QC_TM_DAYS + 1) * sizeof(qc_bar_t));
        kept = QC_TM_DAYS + 1;
    }
    if (kept < 61) {
        snprintf(err, errcap, "Not enough cached %s history for a stress replay", sc->symbol);
        free(bars);
        return -1;
    }
    const size_t ret_n = kept - 1;
    double *rets = malloc(ret_n * sizeof(double));
    char (*dates)[12] = calloc(ret_n, 12);
    if (rets == NULL || dates == NULL) {
        free(rets); free(dates); free(bars);
        snprintf(err, errcap, "Out of memory");
        return -1;
    }
    for (size_t i = 0; i < ret_n; ++i) {
        const double prev = bars[i].close;
        rets[i] = prev != 0.0 ? (bars[i + 1].close - prev) / prev : 0.0;
        json_date(bars[i + 1].timestamp_ns, dates[i]);
    }
    free(bars);
    *rets_out = rets;
    *dates_out = dates;
    *n_out = ret_n;
    return 0;
}

static void emit_report(qc_sb_t *out, const qc_tm_scenario_t *sc, const char *data_source,
                        int is_synthetic, const char *model_note, char (*dates)[12],
                        size_t n, const double *equity, const double *drawdown, double max_dd,
                        size_t max_dd_idx, int has_recovery, size_t recovery_days, double final_equity) {
    qc_sb_append(out, "{\"report_version\":2,\"scenario\":");
    qc_sb_append_json_string(out, sc->name);
    qc_sb_append(out, ",\"crash_label\":");
    qc_sb_append_json_string(out, sc->label);
    qc_sb_append(out, ",\"data_source\":");
    qc_sb_append_json_string(out, data_source);
    qc_sb_appendf(out, ",\"is_synthetic\":%s,\"model_note\":", is_synthetic ? "true" : "false");
    qc_sb_append_json_string(out, model_note);
    char threshold_note[128];
    snprintf(threshold_note, sizeof(threshold_note),
             "Risk Gauntlet reject threshold for this scenario: %.0f%% max drawdown.", sc->threshold);
    qc_sb_append(out, ",\"threshold_note\":");
    qc_sb_append_json_string(out, threshold_note);
    qc_sb_append(out, ",\"dates\":[");
    for (size_t i = 0; i < n; ++i) {
        if (i) qc_sb_append(out, ",");
        qc_sb_append_json_string(out, dates[i]);
    }
    qc_sb_append(out, "],\"equity\":[");
    for (size_t i = 0; i < n; ++i) {
        if (i) qc_sb_append(out, ",");
        qc_sb_append_json_number(out, round_to(equity[i], 100.0));
    }
    qc_sb_append(out, "],\"drawdown\":[");
    for (size_t i = 0; i < n; ++i) {
        if (i) qc_sb_append(out, ",");
        qc_sb_append_json_number(out, round_to(drawdown[i] * 100.0, 10000.0));
    }
    qc_sb_append(out, "],\"max_dd_pct\":");
    qc_sb_append_json_number(out, round_to(max_dd * 100.0, 100.0));
    qc_sb_append(out, ",\"max_dd_date\":");
    qc_sb_append_json_string(out, dates[max_dd_idx]);
    qc_sb_append(out, ",\"recovery_days\":");
    if (has_recovery) qc_sb_appendf(out, "%zu", recovery_days);
    else qc_sb_append(out, "null");
    qc_sb_append(out, ",\"final_equity\":");
    qc_sb_append_json_number(out, round_to(final_equity, 100.0));
    qc_sb_append(out, "}");
}

int qc_time_machine_run_json(const char *data_dir, const char *scenario, qc_sb_t *out) {
    if (data_dir == NULL || out == NULL) return -1;
    if (scenario == NULL) scenario = "2022_crypto_winter";
    const qc_tm_scenario_t *sc = qc_tm_scenario(scenario);
    if (sc == NULL) {
        qc_sb_append(out, "{\"error\":\"Unknown scenario: ");
        qc_sb_append(out, scenario);
        qc_sb_append(out, "\"}");
        return 0;
    }
    double *rets = NULL;
    char (*dates)[12] = NULL;
    size_t n = 0;
    char err[256];
    if (replay_benchmark(data_dir, sc, &rets, &dates, &n, err, sizeof(err)) != 0) {
        qc_sb_t tmp;
        qc_sb_init(&tmp);
        qc_sb_append(&tmp, "{\"error\":");
        qc_sb_append_json_string(&tmp, err);
        qc_sb_append(&tmp, "}");
        qc_sb_append(out, qc_sb_cstr(&tmp));
        qc_sb_free(&tmp);
        return 0;
    }
    double *equity = malloc(n * sizeof(double));
    double *drawdown = malloc(n * sizeof(double));
    if (equity == NULL || drawdown == NULL) {
        free(rets); free(dates); free(equity); free(drawdown);
        return -1;
    }
    if (n == 0) {
        free(rets); free(dates); free(equity); free(drawdown);
        return -1;
    }
    double eq = QC_TM_INITIAL_EQUITY;
    double running_max = eq;
    for (size_t i = 0; i < n; ++i) {
        eq *= 1.0 + rets[i];
        if (eq > running_max) running_max = eq;
        equity[i] = eq;
        drawdown[i] = running_max != 0.0 ? (eq - running_max) / running_max : 0.0;
    }
    /* np.argmin returns the first minimum index. */
    double max_dd = drawdown[0];
    size_t max_dd_idx = 0;
    for (size_t i = 1; i < n; ++i) {
        if (drawdown[i] < max_dd) {
            max_dd = drawdown[i];
            max_dd_idx = i;
        }
    }
    /* Compute peak as running max at that day for the recovery check. */
    double running = 0.0;
    for (size_t i = 0; i <= max_dd_idx; ++i) {
        if (i == 0 || equity[i] > running) running = equity[i];
    }
    const double peak_before = running;
    int has_recovery = 0;
    size_t recovery_days = 0;
    for (size_t i = max_dd_idx; i < n; ++i) {
        if (equity[i] >= peak_before) {
            has_recovery = 1;
            recovery_days = i - max_dd_idx;
            break;
        }
    }
    qc_sb_t report;
    qc_sb_init(&report);
    char data_source[128];
    snprintf(data_source, sizeof(data_source),
             "Cached %s daily closes (Yahoo Finance local cache)", sc->symbol);
    const char *note =
        "Historical replay of cached benchmark daily closes. This tests the benchmark path, "
        "not a strategy, because no strategy return series is stored.";
    emit_report(&report, sc, data_source, 0, note, dates, n, equity, drawdown, max_dd, max_dd_idx,
                has_recovery, recovery_days, equity[n - 1]);
    if (out != NULL) qc_sb_append(out, qc_sb_cstr(&report));

    /* Persist report atomically. */
    char path[640];
    snprintf(path, sizeof(path), "%s/time_machine_report.json", data_dir);
    mkdir_parents(path);
    char tmp[700];
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    FILE *f = fopen(tmp, "wb");
    if (f != NULL) {
        fwrite(qc_sb_cstr(&report), 1, strlen(qc_sb_cstr(&report)), f);
        fclose(f);
        if (rename(tmp, path) != 0) remove(tmp);
    }
    qc_sb_free(&report);
    free(rets); free(dates); free(equity); free(drawdown);
    return 0;
}

int qc_time_machine_report_json(const char *data_dir, qc_sb_t *out) {
    if (data_dir == NULL || out == NULL) return -1;
    char path[640];
    snprintf(path, sizeof(path), "%s/time_machine_report.json", data_dir);
    FILE *f = fopen(path, "rb");
    if (f == NULL) {
        qc_sb_append(out, "{\"status\":\"IDLE\"}");
        return 0;
    }
    fseek(f, 0, SEEK_END);
    const long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz <= 0 || sz > 16 * 1024 * 1024) {
        fclose(f);
        qc_sb_append(out, "{\"status\":\"DEGRADED\"}");
        return 0;
    }
    char *buf = malloc((size_t)sz + 1);
    if (buf == NULL) {
        fclose(f);
        return -1;
    }
    const size_t rd = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    buf[rd] = '\0';
    qc_sb_append(out, buf);
    free(buf);
    return 0;
}

/* ---------- Risk Committee Gauntlet ---------- */

static void add_test(qc_gauntlet_result_t *res, const char *name, int pass, const char *detail) {
    if (res->test_count >= QC_GAUNTLET_MAX_TESTS) return;
    snprintf(res->tests[res->test_count].name, sizeof(res->tests[0].name), "%s", name);
    res->tests[res->test_count].pass = pass;
    snprintf(res->tests[res->test_count].detail, sizeof(res->tests[0].detail), "%s", detail);
    ++res->test_count;
}

static int run_backtest(const char *data_dir, const char *universe_csv, double slippage_bps,
                        qc_backtest_metrics_t *metrics, double **equity_out, size_t *n_days_out) {
    qc_price_matrix_t mat;
    if (qc_load_aligned_closes(data_dir, universe_csv, &mat) != 0) return -1;
    if (mat.n_symbols < 2 || mat.n_days <= 61) {
        qc_price_matrix_free(&mat);
        return -1;
    }
    double *eq = malloc(mat.n_days * sizeof(double));
    double *dd = malloc(mat.n_days * sizeof(double));
    if (eq == NULL || dd == NULL) {
        free(eq); free(dd);
        qc_price_matrix_free(&mat);
        return -1;
    }
    const int rc = qc_backtest_cross_sectional_momentum(mat.prices, mat.n_days, mat.n_symbols, 60,
                                                        slippage_bps, eq, dd, metrics);
    free(dd);
    if (rc != 0) {
        free(eq);
        qc_price_matrix_free(&mat);
        return -1;
    }
    if (equity_out) *equity_out = eq;
    else free(eq);
    if (n_days_out) *n_days_out = mat.n_days;
    qc_price_matrix_free(&mat);
    return 0;
}

typedef struct {
    uint64_t s;
} grng_t;

static uint64_t grng_next(grng_t *r) {
    uint64_t x = r->s;
    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    r->s = x;
    return x * 2685821657736338717ULL;
}

static double grng_uniform(grng_t *r) {
    return (double)(grng_next(r) >> 11) * (1.0 / 9007199254740992.0);
}

static double grng_normal(grng_t *r) {
    double u1 = grng_uniform(r), u2 = grng_uniform(r);
    if (u1 < 1e-12) u1 = 1e-12;
    return sqrt(-2.0 * log(u1)) * cos(6.283185307179586 * u2);
}

static int gauntlet_stress(const char *data_dir, const char *universe_csv,
                           const qc_tm_scenario_t *sc, double *max_dd_pct, int *is_synthetic,
                           double *final_eq) {
    qc_backtest_metrics_t m;
    double *eq = NULL;
    size_t n_days = 0;
    if (run_backtest(data_dir, universe_csv, 5.0, &m, &eq, &n_days) == 0 && n_days > 50) {
        /* Strategy returns from the equity curve, with a generated scenario shock. */
        const size_t rets_n = n_days - 1;
        double *returns = calloc(QC_TM_DAYS, sizeof(double));
        if (returns == NULL) {
            free(eq);
            return -1;
        }
        const size_t start = rets_n >= QC_TM_DAYS ? rets_n - QC_TM_DAYS : 0;
        const size_t pad = rets_n >= QC_TM_DAYS ? 0 : QC_TM_DAYS - rets_n;
        for (size_t i = start; i < rets_n; ++i) {
            double r = (eq[i + 1] - eq[i]) / eq[i];
            if (!isfinite(r)) r = 0.0;
            if (r > 0.05) r = 0.05;
            if (r < -0.05) r = -0.05;
            returns[pad + (i - start)] = r;
        }
        free(eq);
        grng_t rng;
        rng.s = 20221231ULL;
        if (strcmp(sc->name, "2022_crypto_winter") == 0) {
            for (int i = 200; i < 220; ++i) returns[i] += grng_normal(&rng) * 0.020 - 0.015;
        } else if (strcmp(sc->name, "2020_pandemic") == 0) {
            for (int i = 100; i < 110; ++i) returns[i] += grng_normal(&rng) * 0.025 - 0.025;
            for (int i = 110; i < 130; ++i) returns[i] += grng_normal(&rng) * 0.015 + 0.015;
        }
        double equity = QC_TM_INITIAL_EQUITY, peak = equity, mdd = 0.0;
        for (size_t i = 0; i < QC_TM_DAYS; ++i) {
            equity *= 1.0 + returns[i];
            if (equity > peak) peak = equity;
            const double dd = peak != 0.0 ? (equity - peak) / peak : 0.0;
            if (dd < mdd) mdd = dd;
        }
        *max_dd_pct = round_to(mdd * 100.0, 100.0);
        *is_synthetic = strcmp(sc->name, "baseline") != 0;
        *final_eq = equity;
        free(returns);
        return 0;
    }
    free(eq);
    /* Fallback: historical benchmark replay. */
    double *rets = NULL;
    char (*dates)[12] = NULL;
    size_t n = 0;
    char err[128];
    if (replay_benchmark(data_dir, sc, &rets, &dates, &n, err, sizeof(err)) != 0) return -1;
    double equity = QC_TM_INITIAL_EQUITY, peak = equity, mdd = 0.0;
    for (size_t i = 0; i < n; ++i) {
        equity *= 1.0 + rets[i];
        if (equity > peak) peak = equity;
        const double dd = peak != 0.0 ? (equity - peak) / peak : 0.0;
        if (dd < mdd) mdd = dd;
    }
    free(rets);
    free(dates);
    *max_dd_pct = round_to(mdd * 100.0, 100.0);
    *is_synthetic = 0;
    *final_eq = equity;
    return 0;
}

int qc_gauntlet_evaluate(const char *data_dir, const char *strategy_name, double observed_sr,
                         int num_trials, const char *universe_csv, qc_gauntlet_result_t *out) {
    if (out == NULL || strategy_name == NULL || data_dir == NULL) return -1;
    memset(out, 0, sizeof(*out));
    snprintf(out->strategy, sizeof(out->strategy), "%s", strategy_name);
    out->approved = 1;
    if (universe_csv == NULL) universe_csv = "SPY,QQQ,IWM,GLD,TLT";
    if (observed_sr < 0.3) {
        out->approved = 0;
        char detail[128], reason[160];
        snprintf(detail, sizeof(detail), "Sharpe %.2f < 0.30 minimum", observed_sr);
        snprintf(reason, sizeof(reason), "Sharpe %.2f below minimum viable threshold (0.30)", observed_sr);
        add_test(out, "Minimum Sharpe Floor", 0, detail);
        snprintf(out->rejection_reason, sizeof(out->rejection_reason), "%s", reason);
        return 0;
    }
    /* n_obs from the first available universe file, fallback 504. */
    int n_obs = 504;
    char uni_copy[512];
    snprintf(uni_copy, sizeof(uni_copy), "%s", universe_csv);
    char *comma = strchr(uni_copy, ',');
    if (comma != NULL) *comma = '\0';
    char *first_sym = uni_copy;
    while (*first_sym == ' ') ++first_sym;
    qc_bar_t *bars = calloc(6000, sizeof(qc_bar_t));
    if (bars != NULL) {
        size_t bn = 0;
        if (qc_provider_load_symbol(data_dir, first_sym, bars, 6000, &bn) == 0 && bn > 0) {
            n_obs = bn > 30 ? (int)bn : 30;
        }
        free(bars);
    }
    qc_dsr_result_t dsr;
    if (qc_deflated_sharpe_ratio(observed_sr, num_trials, -0.5, 4.0, 252, n_obs, &dsr) != 0) {
        out->approved = 0;
        add_test(out, "Deflated Sharpe Ratio (Overfit Check)", 0, "DSR evaluation failed");
        snprintf(out->rejection_reason, sizeof(out->rejection_reason), "Failed DSR: Likely Overfit");
        return 0;
    }
    char detail[512];
    snprintf(detail, sizeof(detail), "Prob Real: %.1f%% | Threshold SR: %.2f (from %d trials, T=%d)",
             dsr.dsr_probability * 100.0, dsr.expected_max_sr_noise, num_trials, n_obs);
    if (!dsr.is_significant) {
        out->approved = 0;
        add_test(out, "Deflated Sharpe Ratio (Overfit Check)", 0,
                 "Alpha is statistically indistinguishable from random noise.");
        snprintf(out->rejection_reason, sizeof(out->rejection_reason), "Failed DSR: Likely Overfit");
        return 0;
    }
    add_test(out, "Deflated Sharpe Ratio (Overfit Check)", 1, detail);

    /* Test 2: stress drawdown for 2022_crypto_winter. */
    const qc_tm_scenario_t *sc = qc_tm_scenario("2022_crypto_winter");
    double max_dd_pct = 0.0, final_eq = 0.0;
    (void)final_eq;
    int synthetic = 0;
    if (gauntlet_stress(data_dir, universe_csv, sc, &max_dd_pct, &synthetic, &final_eq) == 0) {
        const double threshold = sc->threshold;
        char tname[160];
        snprintf(tname, sizeof(tname), "Time Machine (%s)", sc->label);
        if (max_dd_pct < threshold) {
            out->approved = 0;
            snprintf(detail, sizeof(detail),
                     "Drawdown %.2f%% breaches %.0f%% risk mandate for %s.", max_dd_pct, threshold,
                     sc->name);
            add_test(out, tname, 0, detail);
            snprintf(out->rejection_reason, sizeof(out->rejection_reason),
                     "Failed Stress Test: Catastrophic Tail Risk");
            return 0;
        }
        snprintf(detail, sizeof(detail), "Max DD: %.2f%% (threshold %.0f%%, synthetic=%s)", max_dd_pct,
                 threshold, synthetic ? "True" : "False");
        add_test(out, tname, 1, detail);
    } else {
        out->approved = 0;
        add_test(out, "Time Machine (2022 Crypto Winter)", 0, "Stress replay unavailable");
        snprintf(out->rejection_reason, sizeof(out->rejection_reason),
                 "Failed Stress Test: Catastrophic Tail Risk");
        return 0;
    }

    /* Test 3: friction at 5 vs 15 bps. */
    qc_backtest_metrics_t m5, m15;
    if (run_backtest(data_dir, universe_csv, 5.0, &m5, NULL, NULL) != 0 ||
        run_backtest(data_dir, universe_csv, 15.0, &m15, NULL, NULL) != 0) {
        out->approved = 0;
        add_test(out, "High-Friction Slippage (15 bps)", 0, "Backtest error: universe unavailable");
        snprintf(out->rejection_reason, sizeof(out->rejection_reason),
                 "Failed Friction Test: Data unavailable");
        return 0;
    }
    const double ret5 = round_to(m5.total_return * 100.0, 100.0);
    const double ret15 = round_to(m15.total_return * 100.0, 100.0);
    const double sharpe5 = round_to(m5.sharpe, 100.0);
    const double sharpe15 = round_to(m15.sharpe, 100.0);
    const double drag = ret5 - ret15;
    if (ret15 >= 0.0) {
        snprintf(detail, sizeof(detail),
                 "Survives 15bps: %.2f%% (5bps: %.2f%%, drag %.2fpp, Sharpe %.2f\xE2\x86\x92%.2f)",
                 ret15, ret5, drag, sharpe5, sharpe15);
        add_test(out, "High-Friction Slippage (15 bps)", 1, detail);
    } else if (drag < 10.0 && sharpe15 > 0.1 && sharpe15 >= sharpe5 * 0.5) {
        snprintf(detail, sizeof(detail),
                 "Negative but execution resilient: 5bps %.2f%% \xE2\x86\x92 15bps %.2f%% "
                 "(drag %.2fpp, Sharpe %.2f\xE2\x86\x92%.2f)",
                 ret5, ret15, drag, sharpe5, sharpe15);
        add_test(out, "High-Friction Slippage (15 bps)", 1, detail);
    } else {
        out->approved = 0;
        snprintf(detail, sizeof(detail),
                 "Alpha consumed by slippage: 5bps %.2f%% \xE2\x86\x92 15bps %.2f%% "
                 "(drag %.2fpp, Sharpe %.2f\xE2\x86\x92%.2f)",
                 ret5, ret15, drag, sharpe5, sharpe15);
        add_test(out, "High-Friction Slippage (15 bps)", 0, detail);
        snprintf(out->rejection_reason, sizeof(out->rejection_reason),
                 "Failed Friction Test: Alpha consumed by slippage");
    }
    return 0;
}

int qc_gauntlet_result_json(const qc_gauntlet_result_t *res, qc_sb_t *out) {
    if (res == NULL || out == NULL) return -1;
    qc_sb_append(out, "{\"strategy\":");
    qc_sb_append_json_string(out, res->strategy);
    qc_sb_append(out, ",\"tests\":[");
    for (int i = 0; i < res->test_count; ++i) {
        if (i) qc_sb_append(out, ",");
        qc_sb_append(out, "{\"name\":");
        qc_sb_append_json_string(out, res->tests[i].name);
        qc_sb_append(out, ",\"status\":");
        qc_sb_append_json_string(out, res->tests[i].pass ? "PASS" : "FAIL");
        qc_sb_append(out, ",\"detail\":");
        qc_sb_append_json_string(out, res->tests[i].detail);
        qc_sb_append(out, "}");
    }
    qc_sb_append(out, "],\"verdict\":");
    qc_sb_append_json_string(out, res->approved ? "APPROVED" : "REJECTED");
    qc_sb_append(out, ",\"rejection_reason\":");
    if (res->approved) qc_sb_append(out, "null");
    else qc_sb_append_json_string(out, res->rejection_reason);
    qc_sb_append(out, "}");
    return 0;
}

int qc_decay_health_json(qc_sb_t *out) {
    if (out == NULL) return -1;
    qc_sb_append(out,
                 "{\"models\":[],\"history\":{},\"status\":\"NO_DATA\","
                 "\"message\":\"No measured strategy evaluations are stored yet. "
                 "Decay is not computed.\"}");
    return 0;
}
