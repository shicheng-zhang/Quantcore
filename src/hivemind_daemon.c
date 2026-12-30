#include "nexus/hivemind_daemon.h"
#include "nexus/hivemind.h"
#include "quantcore/cio.h"
#include "quantcore/json.h"
#include "quantcore/market_data.h"
#include "quantcore/stat_arb.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define DAEMON_UNIVERSE "SPY,IVV,GLD,IAU,BTC-USD,ETH-USD"
#define DAEMON_MAX_PAIRS 15

static double pop_std(const double *x, size_t n) {
    if (n == 0) return 0.0;
    double mean = 0.0;
    for (size_t i = 0; i < n; ++i) mean += x[i];
    mean /= (double)n;
    double var = 0.0;
    for (size_t i = 0; i < n; ++i) {
        const double d = x[i] - mean;
        var += d * d;
    }
    return sqrt(var / (double)n);
}

int qc_statarb_scan_pairs(const char *data_dir, qc_statarb_pair_t *out, int max_pairs) {
    if (data_dir == NULL || out == NULL || max_pairs <= 0) return -1;
    char names[QC_ALIGN_MAX_SYMBOLS][QC_MAX_SYMBOL];
    /* Universe restricted to the daemon set; load aligned closes for present symbols. */
    char available[QC_ALIGN_MAX_SYMBOLS][QC_MAX_SYMBOL];
    int n_avail = qc_list_csv_symbols(data_dir, available, QC_ALIGN_MAX_SYMBOLS);
    const char *universe[] = {"SPY", "IVV", "GLD", "IAU", "BTC-USD", "ETH-USD"};
    int n_pair_symbols = 0;
    for (size_t u = 0; u < sizeof(universe) / sizeof(universe[0]); ++u) {
        for (int k = 0; k < n_avail; ++k) {
            if (strcmp(available[k], universe[u]) == 0) {
                snprintf(names[n_pair_symbols++], QC_MAX_SYMBOL, "%s", universe[u]);
                break;
            }
        }
    }
    if (n_pair_symbols < 2) return 0;

    /* Load each pair's aligned series separately (simple and bounded). */
    int found = 0;
    for (int i = 0; i < n_pair_symbols; ++i) {
        for (int j = i + 1; j < n_pair_symbols; ++j) {
            if (found >= max_pairs) break;
            char pair_csv[64];
            snprintf(pair_csv, sizeof(pair_csv), "%s,%s", names[i], names[j]);
            qc_price_matrix_t mat;
            if (qc_load_aligned_closes(data_dir, pair_csv, &mat) != 0) continue;
            if (mat.n_symbols < 2 || mat.n_days < 50) {
                qc_price_matrix_free(&mat);
                continue;
            }
            const size_t n = mat.n_days;
            double *y = malloc(n * sizeof(double));
            double *x = malloc(n * sizeof(double));
            double *spread = malloc(n * sizeof(double));
            double *zs = malloc(n * sizeof(double));
            if (y == NULL || x == NULL || spread == NULL || zs == NULL) {
                free(y); free(x); free(spread); free(zs);
                qc_price_matrix_free(&mat);
                continue;
            }
            for (size_t k = 0; k < n; ++k) {
                y[k] = mat.prices[k * 2];
                x[k] = mat.prices[k * 2 + 1];
            }
            qc_ols_result_t ols;
            int ok = qc_statarb_hedge_ratio(y, x, n, &ols) == 0;
            double hl = 999.0;
            if (ok) {
                qc_statarb_spread(y, x, n, ols.slope, ols.intercept, spread);
                hl = qc_statarb_half_life(spread, n);
                ok = isfinite(hl) && hl >= 1.0 && hl <= 200.0;
            }
            if (ok) {
                double mean = 0.0;
                for (size_t k = 0; k < n; ++k) mean += spread[k];
                mean /= (double)n;
                double sd = pop_std(spread, n);
                if (sd > 0.0) {
                    for (size_t k = 0; k < n; ++k) zs[k] = (spread[k] - mean) / sd;
                } else {
                    ok = 0;
                }
            }
            double sharpe = 0.0;
            if (ok) {
                double *sr = malloc((n - 1) * sizeof(double));
                if (sr == NULL) {
                    ok = 0;
                } else {
                    for (size_t k = 0; k + 1 < n; ++k) {
                        const double z = zs[k + 1];
                        const double sig = z > 0.5 ? -1.0 : (z < -0.5 ? 1.0 : 0.0);
                        sr[k] = sig * (spread[k + 1] - spread[k]);
                    }
                    double smean = 0.0;
                    for (size_t k = 0; k + 1 < n; ++k) smean += sr[k];
                    smean /= (double)(n - 1);
                    const double ssd = pop_std(sr, n - 1);
                    sharpe = ssd > 0.0 ? (smean / ssd) * sqrt(252.0) : 0.0;
                    free(sr);
                }
            }
            if (ok) {
                qc_statarb_pair_t *p = &out[found++];
                memset(p, 0, sizeof(*p));
                snprintf(p->pair, sizeof(p->pair), "%s/%s", names[i], names[j]);
                snprintf(p->s1, sizeof(p->s1), "%s", names[i]);
                snprintf(p->s2, sizeof(p->s2), "%s", names[j]);
                p->beta = ols.slope;
                p->pvalue = NAN;
                p->half_life = hl;
                p->cv_sharpe = sharpe;
                p->current_z = zs[n - 1];
                p->signal = p->current_z > 0.5 ? -1 : (p->current_z < -0.5 ? 1 : 0);
            }
            free(y); free(x); free(spread); free(zs);
            qc_price_matrix_free(&mat);
        }
    }
    /* Sort by cv_sharpe descending. */
    for (int a = 0; a < found; ++a) {
        for (int b = a + 1; b < found; ++b) {
            if (out[b].cv_sharpe > out[a].cv_sharpe) {
                qc_statarb_pair_t tmp = out[a];
                out[a] = out[b];
                out[b] = tmp;
            }
        }
    }
    return found;
}

static void pair_json(qc_sb_t *sb, const qc_statarb_pair_t *p) {
    qc_sb_append(sb, "{\"pair\":");
    qc_sb_append_json_string(sb, p->pair);
    qc_sb_append(sb, ",\"s1\":");
    qc_sb_append_json_string(sb, p->s1);
    qc_sb_append(sb, ",\"s2\":");
    qc_sb_append_json_string(sb, p->s2);
    qc_sb_append(sb, ",\"pvalue\":");
    if (isfinite(p->pvalue)) qc_sb_append_json_number(sb, p->pvalue);
    else qc_sb_append(sb, "null");
    qc_sb_append(sb, ",\"beta\":");
    qc_sb_append_json_number(sb, p->beta);
    qc_sb_append(sb, ",\"half_life\":");
    qc_sb_append_json_number(sb, p->half_life);
    qc_sb_append(sb, ",\"cv_sharpe\":");
    qc_sb_append_json_number(sb, p->cv_sharpe);
    qc_sb_append(sb, ",\"current_z\":");
    qc_sb_append_json_number(sb, p->current_z);
    qc_sb_appendf(sb, ",\"signal\":%d}", p->signal);
}

static void mkdir_parents(const char *path) {
    if (path == NULL) return;
    char buf[512];
    snprintf(buf, sizeof(buf), "%s", path);
    char *slash = strrchr(buf, '/');
    if (slash == NULL) return;
    *slash = '\0';
    for (char *p = buf + 1; *p; ++p) {
        if (*p == '/') { *p = '\0'; mkdir(buf, 0755); *p = '/'; }
    }
    mkdir(buf, 0755);
}

static int write_atomic(const char *path, const char *data) {
    mkdir_parents(path);
    char tmp[700];
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    FILE *f = fopen(tmp, "wb");
    if (f == NULL) return -1;
    fwrite(data, 1, strlen(data), f);
    fflush(f);
    fsync(fileno(f));
    fclose(f);
    if (rename(tmp, path) != 0) {
        remove(tmp);
        return -1;
    }
    return 0;
}

/* Average sentiment of up to the first 10 NEWS_SENTIMENT items. Returns the
 * count of scores found. */
static int feed_sentiment(const char *data_dir, double *avg_out) {
    char path[640];
    snprintf(path, sizeof(path), "%s/satellite_feed.json", data_dir);
    FILE *f = fopen(path, "rb");
    if (f == NULL) return 0;
    fseek(f, 0, SEEK_END);
    const long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz <= 0 || sz > 2 * 1024 * 1024) {
        fclose(f);
        return 0;
    }
    char *buf = malloc((size_t)sz + 1);
    if (buf == NULL) {
        fclose(f);
        return 0;
    }
    const size_t rd = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    buf[rd] = '\0';
    int count = 0;
    double sum = 0.0;
    const char *p = buf;
    while (count < 10 && (p = strstr(p, "\"headline\"")) != NULL) {
        const char *score_key = strstr(p, "\"sentiment_score\"");
        if (score_key == NULL) break;
        const char *colon = strchr(score_key, ':');
        if (colon == NULL) break;
        const char *v = colon + 1;
        while (*v == ' ') ++v;
        if (strncmp(v, "null", 4) != 0) {
            char *end = NULL;
            const double x = strtod(v, &end);
            if (end != v && isfinite(x)) {
                sum += x;
                ++count;
            }
        }
        p = v;
    }
    free(buf);
    if (count == 0) return 0;
    *avg_out = sum / (double)count;
    return count;
}

int qc_hivemind_daemon_step(const char *data_dir) {
    if (data_dir == NULL) return -1;
    qc_statarb_pair_t pairs[DAEMON_MAX_PAIRS];
    const int n_pairs = qc_statarb_scan_pairs(data_dir, pairs, DAEMON_MAX_PAIRS);
    if (n_pairs <= 0) return 0;
    const qc_statarb_pair_t *best = &pairs[0];

    int veto = 0;
    double avg_sent = 0.0;
    if (feed_sentiment(data_dir, &avg_sent) > 0) {
        if ((best->signal == 1 && avg_sent < -0.5) || (best->signal == -1 && avg_sent > 0.5))
            veto = 1;
    }
    char veto_path[640];
    snprintf(veto_path, sizeof(veto_path), "%s/veto_count.json", data_dir);

    HiveMindState snap;
    memset(&snap, 0, sizeof(snap));
    nexus_hivemind_t hm;
    int mapped = 0;
    char hm_path[640];
    snprintf(hm_path, sizeof(hm_path), "%s/hivemind.dat", data_dir);
    if (nexus_hivemind_open(&hm, hm_path) == 0) mapped = 1;
    if (veto) {
        qc_veto_increment(veto_path);
        if (mapped) {
            nexus_hivemind_read(&hm, &snap);
        }
    } else if (mapped) {
        HiveMindState *st = hm.state;
        st->statarb_signal = (int8_t)best->signal;
        st->statarb_hedge_ratio = best->beta;
        st->statarb_spread_z = best->current_z;
        memset(st->statarb_pair_s1, 0, sizeof(st->statarb_pair_s1));
        memset(st->statarb_pair_s2, 0, sizeof(st->statarb_pair_s2));
        memcpy(st->statarb_pair_s1, best->s1, strlen(best->s1) < 16 ? strlen(best->s1) : 15);
        memcpy(st->statarb_pair_s2, best->s2, strlen(best->s2) < 16 ? strlen(best->s2) : 15);
        const char *syms[2] = {best->s1, best->s2};
        const double weights[2] = {0.5, 0.5};
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        const uint64_t now_ns = (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
        nexus_hivemind_publish_weights(&hm, now_ns, 2, syms, weights, 0.02);
        nexus_hivemind_read(&hm, &snap);
        nexus_hivemind_close(&hm);
    }

    /* stat_arb_ui.json */
    qc_sb_t sb;
    qc_sb_init(&sb);
    qc_sb_append(&sb, "{\"active\":true,\"top_pairs\":[");
    const int top_n = n_pairs < 5 ? n_pairs : 5;
    for (int k = 0; k < top_n; ++k) {
        if (k) qc_sb_append(&sb, ",");
        pair_json(&sb, &pairs[k]);
    }
    qc_sb_append(&sb, "],\"active_pair\":");
    pair_json(&sb, best);
    qc_sb_append(&sb, "}");
    char ui_path[640];
    snprintf(ui_path, sizeof(ui_path), "%s/stat_arb_ui.json", data_dir);
    write_atomic(ui_path, qc_sb_cstr(&sb));
    qc_sb_clear(&sb);

    /* hivemind_ui.json */
    qc_sb_append(&sb, "{\"active\":true,\"status\":\"ACTIVE\",\"sequence\":");
    qc_sb_appendf(&sb, "%llu", (unsigned long long)snap.sequence);
    qc_sb_append(&sb, ",\"assets\":[");
    qc_sb_append_json_string(&sb, best->s1);
    qc_sb_append(&sb, ",");
    qc_sb_append_json_string(&sb, best->s2);
    qc_sb_append(&sb, "],\"weights\":[0.5,0.5],\"regime_vol\":");
    qc_sb_append_json_number(&sb, snap.regime_vol > 0.0 ? snap.regime_vol : 0.02);
    qc_sb_append(&sb, ",\"cpp_slippage\":");
    qc_sb_append_json_number(&sb, snap.total_slippage);
    qc_sb_append(&sb, ",\"cpp_pnl\":");
    qc_sb_append_json_number(&sb, snap.realized_pnl);
    qc_sb_append(&sb, ",\"cpp_simulated_pnl\":");
    qc_sb_append_json_number(&sb, snap.simulated_pnl);
    qc_sb_appendf(&sb, ",\"cpp_orders\":%u", (unsigned)snap.orders_sent);
    qc_sb_appendf(&sb, ",\"py_timestamp\":%llu", (unsigned long long)snap.py_timestamp);
    qc_sb_appendf(&sb, ",\"cpp_timestamp\":%llu", (unsigned long long)snap.cpp_timestamp);
    qc_sb_append(&sb, "}");
    snprintf(ui_path, sizeof(ui_path), "%s/hivemind_ui.json", data_dir);
    write_atomic(ui_path, qc_sb_cstr(&sb));
    qc_sb_free(&sb);
    return 0;
}

int qc_hivemind_daemon_run(const char *data_dir, volatile int *stop_flag) {
    if (data_dir == NULL) return -1;
    while (stop_flag == NULL || !(*stop_flag)) {
        qc_hivemind_daemon_step(data_dir);
        for (int s = 0; s < 10; ++s) {
            if (stop_flag != NULL && *stop_flag) break;
            sleep(1);
        }
    }
    return 0;
}
