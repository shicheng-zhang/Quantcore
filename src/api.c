#include "api_common.h"
#include "quantcore/cio.h"
#include "quantcore/exec_algos.h"
#include "quantcore/feature_engine.h"
#include "quantcore/market_data.h"
#include "quantcore/paper_ledger.h"
#include "quantcore/prediction.h"
#include "quantcore/provider.h"
#include "quantcore/security.h"
#include "nexus/audit_ledger.h"
#include "nexus/supervisor.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/* ---------- Common helpers ---------- */

int qc_api_valid_symbol(const char *s) {
    if (s == NULL) return 0;
    const size_t len = strlen(s);
    if (len < 1 || len > 16) return 0;
    for (size_t i = 0; i < len; ++i) {
        const unsigned char c = (unsigned char)s[i];
        if (!isalnum(c) && c != '.' && c != '_' && c != '-') return 0;
    }
    return 1;
}

void qc_api_upper_symbol(const char *s, char out[QC_MAX_SYMBOL]) {
    memset(out, 0, QC_MAX_SYMBOL);
    size_t i = 0;
    for (; s != NULL && s[i] != '\0' && i + 1 < QC_MAX_SYMBOL; ++i)
        out[i] = (char)toupper((unsigned char)s[i]);
    out[i] = '\0';
}

void qc_api_iso_now(char *out, size_t cap) {
    const time_t now = time(NULL);
    struct tm tm;
    gmtime_r(&now, &tm);
    strftime(out, cap, "%Y-%m-%dT%H:%M:%SZ", &tm);
}

void qc_api_reply(qc_http_response_t *res, int status, qc_sb_t *sb) {
    qc_http_res_json(res, status, qc_sb_cstr(sb));
    qc_sb_free(sb);
}

int qc_api_control(const qc_http_request_t *req, qc_http_response_t *res) {
    char err[256];
    if (qc_security_check_control(req, err, sizeof(err)) != 0) {
        qc_http_res_error(res, 403, err);
        return -1;
    }
    return 0;
}

void qc_api_degraded(qc_http_response_t *res, const char *component, const char *detail,
                     const char *extra_fields) {
    qc_sb_t sb;
    qc_sb_init(&sb);
    qc_sb_append(&sb, "{\"error\":");
    char msg[256];
    if (detail != NULL && detail[0] != '\0') snprintf(msg, sizeof(msg), "%s", detail);
    else snprintf(msg, sizeof(msg), "%s unavailable", component != NULL ? component : "Service");
    qc_sb_append_json_string(&sb, msg);
    qc_sb_append(&sb, ",\"degraded\":true");
    if (extra_fields != NULL && extra_fields[0] != '\0') {
        qc_sb_append(&sb, ",");
        qc_sb_append(&sb, extra_fields);
    }
    qc_sb_append(&sb, "}");
    qc_api_reply(res, 503, &sb);
}

int qc_api_parse_order(const char *body, char *symbol, char *side, double *qty, char *algo,
                       char *err, size_t errcap) {
    char sym[64], sd[32], al[32];
    if (body == NULL || !qc_json_get_string(body, "symbol", sym, sizeof(sym))) {
        snprintf(err, errcap, "symbol: field required");
        return -1;
    }
    if (!qc_json_get_string(body, "side", sd, sizeof(sd))) {
        snprintf(err, errcap, "side: field required");
        return -1;
    }
    if (!qc_json_get_double(body, "qty", qty)) {
        snprintf(err, errcap, "qty: field required");
        return -1;
    }
    if (!qc_json_get_string(body, "algo", al, sizeof(al))) {
        snprintf(err, errcap, "algo: field required");
        return -1;
    }
    qc_api_upper_symbol(sym, symbol);
    qc_api_upper_symbol(sd, side);
    qc_api_upper_symbol(al, algo);
    if (!qc_api_valid_symbol(symbol)) {
        snprintf(err, errcap, "symbol: invalid symbol");
        return -1;
    }
    if (strcmp(side, "BUY") != 0 && strcmp(side, "SELL") != 0) {
        snprintf(err, errcap, "side: must be BUY or SELL");
        return -1;
    }
    if (!isfinite(*qty) || *qty <= 0.0 || *qty > 1000000.0 || rint(*qty) != *qty) {
        snprintf(err, errcap, "qty: must be an integer between 1 and 1000000");
        return -1;
    }
    if (strcmp(algo, "MARKET") != 0 && strcmp(algo, "VWAP") != 0 && strcmp(algo, "TWAP") != 0) {
        snprintf(err, errcap, "algo: must be MARKET, VWAP or TWAP");
        return -1;
    }
    return 0;
}

int qc_api_read_capped(const char *path, char **out, size_t max_bytes) {
    if (path == NULL || out == NULL) return -1;
    *out = NULL;
    FILE *f = fopen(path, "rb");
    if (f == NULL) return -1;
    fseek(f, 0, SEEK_END);
    const long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz < 0 || (size_t)sz > max_bytes) {
        fclose(f);
        return -1;
    }
    char *buf = malloc((size_t)sz + 1);
    if (buf == NULL) {
        fclose(f);
        return -1;
    }
    const size_t rd = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    buf[rd] = '\0';
    *out = buf;
    return 0;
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

int qc_api_write_atomic(const char *path, const char *data) {
    if (path == NULL || data == NULL) return -1;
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

void qc_api_read_json_or(const char *path, const char *fallback, qc_http_response_t *res) {
    char *raw = NULL;
    if (qc_api_read_capped(path, &raw, 8 * 1024 * 1024) != 0 || raw == NULL) {
        qc_http_res_json(res, 200, fallback);
        return;
    }
    const char *s = raw;
    while (*s && isspace((unsigned char)*s)) ++s;
    size_t len = strlen(s);
    while (len > 0 && isspace((unsigned char)s[len - 1])) --len;
    if (len == 0) {
        qc_http_res_json(res, 200, fallback);
    } else {
        char *tmp = malloc(len + 1);
        if (tmp == NULL) {
            qc_http_res_json(res, 200, fallback);
        } else {
            memcpy(tmp, s, len);
            tmp[len] = '\0';
            qc_http_res_json(res, 200, tmp);
            free(tmp);
        }
    }
    free(raw);
}

static int is_removed(const qc_app_t *app, const char *symbol) {
    char path[640];
    snprintf(path, sizeof(path), "%s/symbols_removed.txt", app->data_dir);
    FILE *f = fopen(path, "r");
    if (f == NULL) return 0;
    char line[64];
    int found = 0;
    while (fgets(line, sizeof(line), f) != NULL) {
        char *nl = strpbrk(line, "\r\n");
        if (nl) *nl = '\0';
        if (strcmp(line, symbol) == 0) { found = 1; break; }
    }
    fclose(f);
    return found;
}

int qc_api_symbols(const qc_app_t *app, char out[][QC_MAX_SYMBOL], int max) {
    char all[64][QC_MAX_SYMBOL];
    int n = qc_list_csv_symbols(app->data_dir, all, 64);
    int kept = 0;
    for (int i = 0; i < n && kept < max; ++i) {
        if (is_removed(app, all[i])) continue;
        snprintf(out[kept++], QC_MAX_SYMBOL, "%s", all[i]);
    }
    return kept;
}

static int append_json_double_or_null(qc_sb_t *sb, double x) {
    if (!isfinite(x)) return qc_sb_append(sb, "null");
    return qc_sb_append_json_number(sb, x);
}


static qc_bar_t *load_symbol_bars(const qc_app_t *app, const char *symbol, size_t *n_out) {
    qc_bar_t *bars = calloc(6000, sizeof(qc_bar_t));
    if (bars == NULL) return NULL;
    size_t n = 0;
    if (qc_provider_load_symbol(app->data_dir, symbol, bars, 6000, &n) != 0 || n == 0) {
        free(bars);
        return NULL;
    }
    if (bars[0].timestamp_ns > bars[n - 1].timestamp_ns) {
        for (size_t i = 0; i < n / 2; ++i) {
            qc_bar_t tmp = bars[i];
            bars[i] = bars[n - 1 - i];
            bars[n - 1 - i] = tmp;
        }
    }
    *n_out = n;
    return bars;
}

static void date_str(int64_t ts_ns, char out[12]) {
    const time_t t = (time_t)(ts_ns / 1000000000LL);
    struct tm tm;
    gmtime_r(&t, &tm);
    strftime(out, 12, "%Y-%m-%d", &tm);
}

/* ---------- Analytics ---------- */

static int h_health(void *ctx, const qc_http_request_t *req, qc_http_response_t *res) {
    (void)ctx; (void)req;
    qc_http_res_json(res, 200, "{\"status\":\"ok\",\"backend\":\"c\"}");
    return 0;
}

static int h_overview(void *ctx, const qc_http_request_t *req, qc_http_response_t *res) {
    (void)req;
    qc_app_t *app = ctx;
    char syms[64][QC_MAX_SYMBOL];
    const int n = qc_api_symbols(app, syms, 64);
    qc_sb_t sb;
    qc_sb_init(&sb);
    qc_sb_appendf(&sb, "{\"total_symbols\":%d,\"latest_prices\":{", n);
    int emitted = 0;
    for (int i = 0; i < n && emitted < 6; ++i) {
        const double price = qc_broker_local_mark_price(&app->broker, syms[i]);
        if (!isfinite(price) || price <= 0.0) continue;
        if (emitted) qc_sb_append(&sb, ",");
        qc_sb_append_json_string(&sb, syms[i]);
        qc_sb_append(&sb, ":");
        qc_sb_append_json_number(&sb, price);
        ++emitted;
    }
    qc_sb_append(&sb, "},\"system_status\":\"Active\",\"last_update\":");
    char iso[40];
    qc_api_iso_now(iso, sizeof(iso));
    qc_sb_append_json_string(&sb, iso);
    qc_sb_append(&sb, "}");
    qc_api_reply(res, 200, &sb);
    return 0;
}

static int h_symbols_list(void *ctx, const qc_http_request_t *req, qc_http_response_t *res) {
    (void)req;
    qc_app_t *app = ctx;
    char syms[64][QC_MAX_SYMBOL];
    const int n = qc_api_symbols(app, syms, 64);
    qc_sb_t sb;
    qc_sb_init(&sb);
    qc_sb_append(&sb, "[");
    for (int i = 0; i < n; ++i) {
        if (i) qc_sb_append(&sb, ",");
        qc_sb_append_json_string(&sb, syms[i]);
    }
    qc_sb_append(&sb, "]");
    qc_api_reply(res, 200, &sb);
    return 0;
}

static void rewrite_removed_without(const qc_app_t *app, const char *symbol) {
    char path[640];
    snprintf(path, sizeof(path), "%s/symbols_removed.txt", app->data_dir);
    FILE *f = fopen(path, "r");
    if (f == NULL) return;
    qc_sb_t sb;
    qc_sb_init(&sb);
    char line[64];
    while (fgets(line, sizeof(line), f) != NULL) {
        char *nl = strpbrk(line, "\r\n");
        if (nl) *nl = '\0';
        if (line[0] == '\0' || strcmp(line, symbol) == 0) continue;
        qc_sb_append(&sb, line);
        qc_sb_append(&sb, "\n");
    }
    fclose(f);
    remove(path);
    if (sb.len > 0) qc_api_write_atomic(path, qc_sb_cstr(&sb));
    qc_sb_free(&sb);
}

static int h_symbols_add(void *ctx, const qc_http_request_t *req, qc_http_response_t *res) {
    if (qc_api_control(req, res) != 0) return 0;
    qc_app_t *app = ctx;
    char sym_raw[64], sym[QC_MAX_SYMBOL];
    if (req->body == NULL || !qc_json_get_string(req->body, "symbol", sym_raw, sizeof(sym_raw)) ||
        !qc_api_valid_symbol(sym_raw)) {
        qc_http_res_error(res, 422, "symbol: invalid symbol");
        return 0;
    }
    qc_api_upper_symbol(sym_raw, sym);
    char path[640];
    snprintf(path, sizeof(path), "%s/csv/equities/%s.csv", app->data_dir, sym);
    struct stat st;
    if (stat(path, &st) == 0) {
        rewrite_removed_without(app, sym);
        qc_sb_t sb;
        qc_sb_init(&sb);
        qc_sb_append(&sb, "{\"status\":\"success\",\"symbol\":");
        qc_sb_append_json_string(&sb, sym);
        qc_sb_append(&sb, "}");
        qc_api_reply(res, 200, &sb);
    } else {
        qc_sb_t sb;
        qc_sb_init(&sb);
        qc_sb_append(&sb, "{\"detail\":\"No data found for ");
        qc_sb_append(&sb, sym);
        qc_sb_append(&sb, " from any configured provider.\"}");
        qc_api_reply(res, 400, &sb);
    }
    return 0;
}

static int h_symbols_remove(void *ctx, const qc_http_request_t *req, qc_http_response_t *res) {
    if (qc_api_control(req, res) != 0) return 0;
    qc_app_t *app = ctx;
    const char *raw = qc_http_param(req, 0);
    if (!qc_api_valid_symbol(raw)) {
        qc_http_res_error(res, 404, "Invalid symbol");
        return 0;
    }
    char sym[QC_MAX_SYMBOL];
    qc_api_upper_symbol(raw, sym);
    char syms[64][QC_MAX_SYMBOL];
    const int n = qc_api_symbols(app, syms, 64);
    int found = 0;
    for (int i = 0; i < n; ++i) if (strcmp(syms[i], sym) == 0) found = 1;
    if (!found) {
        qc_http_res_error(res, 404, "Symbol not found");
        return 0;
    }
    char path[640];
    snprintf(path, sizeof(path), "%s/symbols_removed.txt", app->data_dir);
    mkdir_parents(path);
    FILE *f = fopen(path, "a");
    if (f != NULL) {
        fprintf(f, "%s\n", sym);
        fclose(f);
    }
    qc_http_res_json(res, 200, "{\"status\":\"success\"}");
    return 0;
}

/* Cutoff timestamp for a trend period, anchored at the last bar. 0 = full history. */
static int64_t trend_period_cutoff_ns(const char *period, time_t last_t) {
    if (period == NULL || strcmp(period, "max") == 0) return 0;
    if (strcmp(period, "ytd") == 0) {
        struct tm tm;
        gmtime_r(&last_t, &tm);
        tm.tm_mon = 0;
        tm.tm_mday = 1;
        tm.tm_hour = 0;
        tm.tm_min = 0;
        tm.tm_sec = 0;
        return (int64_t)timegm(&tm) * 1000000000LL;
    }
    long days = 365;
    if (strcmp(period, "1d") == 0) days = 1;
    else if (strcmp(period, "5d") == 0) days = 5;
    else if (strcmp(period, "7d") == 0) days = 7;
    else if (strcmp(period, "1mo") == 0) days = 30;
    else if (strcmp(period, "2mo") == 0) days = 60;
    else if (strcmp(period, "3mo") == 0) days = 90;
    else if (strcmp(period, "6mo") == 0) days = 180;
    else if (strcmp(period, "1y") == 0) days = 365;
    else if (strcmp(period, "2y") == 0) days = 730;
    else if (strcmp(period, "5y") == 0) days = 1825;
    else if (strcmp(period, "10y") == 0) days = 3650;
    return ((int64_t)last_t - (int64_t)days * 86400LL) * 1000000000LL;
}

static int build_trend_json(const qc_app_t *app, const char *symbol, const char *period,
                            const char *interval, qc_sb_t *sb) {
    size_t nb = 0;
    qc_bar_t *bars = load_symbol_bars(app, symbol, &nb);
    if (bars == NULL) {
        qc_sb_append(sb, "{\"error\":\"No usable data for ");
        qc_sb_append(sb, symbol);
        qc_sb_append(sb, " (local cache unavailable)\"}");
        return 0;
    }
    if (period == NULL || period[0] == '\0') period = "1y";
    if (interval == NULL || interval[0] == '\0') interval = "1d";
    const int weekly = strcmp(interval, "1wk") == 0;
    const char *eff_interval = weekly ? "1wk" : "1d";

    /* Local cache holds daily bars. 1wk is resampled to weekly closes; other
     * requested intervals fall back to daily bars. */
    const size_t cap = nb;
    int64_t *ts = calloc(cap, sizeof(int64_t));
    double *prices = calloc(cap, sizeof(double));
    double *volumes = calloc(cap, sizeof(double));
    double *sma20 = calloc(cap, sizeof(double));
    double *sma50 = calloc(cap, sizeof(double));
    double *zscore = calloc(cap, sizeof(double));
    char (*dates)[12] = calloc(cap, 12);
    if (!ts || !prices || !volumes || !sma20 || !sma50 || !zscore || !dates) {
        free(bars); free(ts); free(prices); free(volumes); free(sma20); free(sma50);
        free(zscore); free(dates);
        return -1;
    }
    size_t n = 0;
    if (!weekly) {
        for (size_t i = 0; i < nb; ++i) {
            ts[n] = bars[i].timestamp_ns;
            prices[n] = bars[i].close;
            volumes[n] = bars[i].volume;
            date_str(ts[n], dates[n]);
            ++n;
        }
    } else {
        int64_t last_wk = 0;
        for (size_t i = 0; i < nb; ++i) {
            const int64_t t = bars[i].timestamp_ns;
            const int64_t wk = (t / 1000000000LL + 3LL * 86400LL) / (7LL * 86400LL);
            if (n > 0 && wk == last_wk) {
                ts[n - 1] = t;
                prices[n - 1] = bars[i].close;
                volumes[n - 1] += bars[i].volume;
                date_str(t, dates[n - 1]);
            } else {
                ts[n] = t;
                prices[n] = bars[i].close;
                volumes[n] = bars[i].volume;
                date_str(t, dates[n]);
                last_wk = wk;
                ++n;
            }
        }
    }
    free(bars);
    if (n == 0) {
        free(ts); free(prices); free(volumes); free(sma20); free(sma50); free(zscore); free(dates);
        qc_sb_append(sb, "{\"error\":\"No usable data for ");
        qc_sb_append(sb, symbol);
        qc_sb_append(sb, "\"}");
        return 0;
    }

    /* Indicators use the full series, so lines are valid at the left edge of
     * any selected window. Signals are then kept only inside the window. */
    qc_rolling_mean(prices, n, 20, sma20);
    qc_rolling_mean(prices, n, 50, sma50);
    qc_rolling_zscore(prices, n, 50, zscore);

    const time_t last_t = (time_t)(ts[n - 1] / 1000000000LL);
    const int64_t cutoff = trend_period_cutoff_ns(period, last_t);
    size_t start = 0;
    if (cutoff > 0) {
        while (start < n && ts[start] < cutoff) ++start;
        if (start >= n) start = n - 1;
    }

    typedef struct { char date[12]; char type[6]; double price; } sig_t;
    sig_t sigs[10];
    int nsig = 0;
    for (size_t i = start; i < n; ++i) {
        if (!isfinite(zscore[i])) continue;
        if (zscore[i] == 0.0 && i < 50) continue;
        const char *type = NULL;
        if (zscore[i] > 2.0) type = "SELL";
        else if (zscore[i] < -2.0) type = "BUY";
        if (type == NULL) continue;
        if (nsig == 10) {
            memmove(&sigs[0], &sigs[1], 9 * sizeof(sig_t));
            --nsig;
        }
        snprintf(sigs[nsig].date, sizeof(sigs[nsig].date), "%s", dates[i]);
        snprintf(sigs[nsig].type, sizeof(sigs[nsig].type), "%s", type);
        sigs[nsig].price = prices[i];
        ++nsig;
    }
    const double current_price = prices[n - 1];
    const double cur_sma20 = sma20[n - 1];
    const char *trend = isfinite(cur_sma20) && current_price > cur_sma20 ? "BULLISH" : "BEARISH";
    double price_change = 0.0;
    if (n > 1 && prices[n - 2] != 0.0) price_change = (prices[n - 1] - prices[n - 2]) / prices[n - 2] * 100.0;

    qc_sb_append(sb, "{\"symbol\":");
    qc_sb_append_json_string(sb, symbol);
    qc_sb_append(sb, ",\"period\":");
    qc_sb_append_json_string(sb, period);
    qc_sb_append(sb, ",\"dates\":[");
    for (size_t i = start; i < n; ++i) { if (i > start) qc_sb_append(sb, ","); qc_sb_append_json_string(sb, dates[i]); }
    qc_sb_append(sb, "],\"prices\":[");
    for (size_t i = start; i < n; ++i) { if (i > start) qc_sb_append(sb, ","); qc_sb_append_json_number(sb, prices[i]); }
    qc_sb_append(sb, "],\"volumes\":[");
    for (size_t i = start; i < n; ++i) { if (i > start) qc_sb_append(sb, ","); qc_sb_append_json_number(sb, volumes[i]); }
    qc_sb_append(sb, "],\"sma_20\":[");
    for (size_t i = start; i < n; ++i) { if (i > start) qc_sb_append(sb, ","); append_json_double_or_null(sb, sma20[i]); }
    qc_sb_append(sb, "],\"sma_50\":[");
    for (size_t i = start; i < n; ++i) { if (i > start) qc_sb_append(sb, ","); append_json_double_or_null(sb, sma50[i]); }
    qc_sb_append(sb, "],\"zscore\":[");
    for (size_t i = start; i < n; ++i) { if (i > start) qc_sb_append(sb, ","); append_json_double_or_null(sb, zscore[i]); }
    qc_sb_append(sb, "],\"signals\":[");
    for (int k = 0; k < nsig; ++k) {
        if (k) qc_sb_append(sb, ",");
        qc_sb_append(sb, "{\"date\":");
        qc_sb_append_json_string(sb, sigs[k].date);
        qc_sb_append(sb, ",\"type\":");
        qc_sb_append_json_string(sb, sigs[k].type);
        qc_sb_append(sb, ",\"price\":");
        qc_sb_append_json_number(sb, sigs[k].price);
        qc_sb_append(sb, "}");
    }
    qc_sb_append(sb, "],\"current_trend\":");
    qc_sb_append_json_string(sb, trend);
    qc_sb_append(sb, ",\"current_price\":");
    qc_sb_append_json_number(sb, current_price);
    qc_sb_append(sb, ",\"price_change\":");
    qc_sb_append_json_number(sb, price_change);
    qc_sb_append(sb, ",\"data_source\":\"local_cache\",\"data_interval\":");
    qc_sb_append_json_string(sb, eff_interval);
    qc_sb_append(sb, ",\"requested_interval\":");
    qc_sb_append_json_string(sb, interval);
    qc_sb_append(sb, "}");
    free(ts); free(prices); free(volumes); free(sma20); free(sma50); free(zscore); free(dates);
    return 0;
}

static int h_trend(void *ctx, const qc_http_request_t *req, qc_http_response_t *res) {
    qc_app_t *app = ctx;
    const char *raw = qc_http_param(req, 0);
    if (!qc_api_valid_symbol(raw)) {
        qc_http_res_error(res, 404, "Not Found");
        return 0;
    }
    char sym[QC_MAX_SYMBOL];
    qc_api_upper_symbol(raw, sym);
    char period[16], interval[16];
    if (!qc_http_query_get(req, "period", period, sizeof(period)) || period[0] == '\0')
        snprintf(period, sizeof(period), "1y");
    if (!qc_http_query_get(req, "interval", interval, sizeof(interval)) || interval[0] == '\0')
        snprintf(interval, sizeof(interval), "1d");
    qc_sb_t sb;
    qc_sb_init(&sb);
    if (build_trend_json(app, sym, period, interval, &sb) != 0) {
        qc_sb_free(&sb);
        qc_http_res_error(res, 500, "Out of memory");
        return 0;
    }
    qc_api_reply(res, 200, &sb);
    return 0;
}

/* Shared prediction object emitter. dates_opt may be NULL. */
static void emit_prediction_json(qc_sb_t *sb, const qc_prediction_t *p,
                                 char (*dates_opt)[12], int horizon) {
    const char *score_note =
        "conviction_score, heuristic_score, confidence_score and threshold probabilities are "
        "heuristic model scores, not calibrated probabilities";
    qc_sb_append(sb, "{\"current_price\":");
    qc_sb_append_json_number(sb, p->current_price);
    qc_sb_append(sb, ",\"regime\":");
    qc_sb_append_json_string(sb, p->regime);
    qc_sb_append(sb, ",\"regime_description\":");
    qc_sb_append_json_string(sb, p->regime_description);
    qc_sb_append(sb, ",\"directional_bias\":");
    qc_sb_append_json_string(sb, p->bias);
    qc_sb_append(sb, ",\"action\":");
    qc_sb_append_json_string(sb, p->action);
    qc_sb_appendf(sb, ",\"conviction_score\":%d,\"score_note\":", p->conviction);
    qc_sb_append_json_string(sb, score_note);
    qc_sb_append(sb, ",\"hurst_exponent\":");
    qc_sb_append_json_number(sb, p->hurst);
    qc_sb_append(sb, ",\"annualized_volatility\":");
    qc_sb_append_json_number(sb, p->annualized_volatility_pct);
    qc_sb_append(sb, ",\"atr\":");
    qc_sb_append_json_number(sb, p->atr);
    qc_sb_append(sb, ",\"mean_reversion_gravity\":");
    qc_sb_append_json_number(sb, p->mean_reversion_gravity);
    qc_sb_append(sb, ",\"volume_profile\":{\"poc\":");
    qc_sb_append_json_number(sb, p->vprofile.poc);
    qc_sb_append(sb, ",\"vah\":");
    qc_sb_append_json_number(sb, p->vprofile.vah);
    qc_sb_append(sb, ",\"val\":");
    qc_sb_append_json_number(sb, p->vprofile.val);
    qc_sb_append(sb, ",\"profile\":[");
    for (size_t i = 0; i < p->vprofile.n_levels; ++i) {
        if (i) qc_sb_append(sb, ",");
        qc_sb_append(sb, "{\"price\":");
        qc_sb_append_json_number(sb, p->vprofile.levels[i].price);
        qc_sb_append(sb, ",\"volume\":");
        qc_sb_append_json_number(sb, p->vprofile.levels[i].volume);
        qc_sb_appendf(sb, ",\"is_poc\":%s,\"in_value_area\":%s}",
                      p->vprofile.levels[i].is_poc ? "true" : "false",
                      p->vprofile.levels[i].in_value_area ? "true" : "false");
    }
    qc_sb_append(sb, "]},\"key_levels\":{\"resistance_2\":");
    qc_sb_append_json_number(sb, p->resistance_2);
    qc_sb_append(sb, ",\"resistance_1\":");
    qc_sb_append_json_number(sb, p->resistance_1);
    qc_sb_append(sb, ",\"poc\":");
    qc_sb_append_json_number(sb, p->poc);
    qc_sb_append(sb, ",\"vah\":");
    qc_sb_append_json_number(sb, p->vah);
    qc_sb_append(sb, ",\"val\":");
    qc_sb_append_json_number(sb, p->val);
    qc_sb_append(sb, ",\"support_1\":");
    qc_sb_append_json_number(sb, p->support_1);
    qc_sb_append(sb, ",\"support_2\":");
    qc_sb_append_json_number(sb, p->support_2);
    qc_sb_append(sb, ",\"vwap\":");
    qc_sb_append_json_number(sb, p->vwap);
    qc_sb_append(sb, "},\"scenarios\":{\"bull\":{\"label\":\"Bull Breakout / Expansion\",\"target_price\":");
    qc_sb_append_json_number(sb, p->bull_target);
    qc_sb_append(sb, ",\"expected_move_pct\":");
    qc_sb_append_json_number(sb, p->bull_move_pct);
    qc_sb_append(sb, ",\"probability_pct\":");
    qc_sb_append_json_number(sb, p->bull_prob_pct);
    qc_sb_append(sb, "},\"base\":{\"label\":\"Base Consensus Trajectory\",\"target_price\":");
    qc_sb_append_json_number(sb, p->base_target);
    qc_sb_append(sb, ",\"expected_move_pct\":");
    qc_sb_append_json_number(sb, p->base_move_pct);
    qc_sb_append(sb, ",\"probability_pct\":");
    qc_sb_append_json_number(sb, p->base_prob_pct);
    qc_sb_append(sb, "},\"bear\":{\"label\":\"Bear Breakdown / Mean-Reversion Flush\",\"target_price\":");
    qc_sb_append_json_number(sb, p->bear_target);
    qc_sb_append(sb, ",\"expected_move_pct\":");
    qc_sb_append_json_number(sb, p->bear_move_pct);
    qc_sb_append(sb, ",\"probability_pct\":");
    qc_sb_append_json_number(sb, p->bear_prob_pct);
    qc_sb_append(sb, "}},\"trade_blueprint\":{\"recommended_action\":");
    qc_sb_append_json_string(sb, p->action);
    qc_sb_appendf(sb, ",\"entry_zone\":\"$%.2f - $%.2f\",\"stop_loss\":", p->entry_low, p->entry_high);
    qc_sb_append_json_number(sb, p->stop_loss);
    qc_sb_append(sb, ",\"target_1\":");
    qc_sb_append_json_number(sb, p->target_1);
    qc_sb_append(sb, ",\"target_2\":");
    qc_sb_append_json_number(sb, p->target_2);
    qc_sb_append(sb, ",\"risk_reward_ratio\":");
    qc_sb_append_json_number(sb, p->rr_ratio);
    qc_sb_appendf(sb, ",\"conviction_pct\":%d},\"forecast_steps\":[", p->conviction);
    for (int s = 1; s <= horizon; ++s) {
        if (s > 1) qc_sb_append(sb, ",");
        qc_sb_appendf(sb, "{\"step\":%d", s);
        if (dates_opt != NULL) {
            qc_sb_append(sb, ",\"date\":");
            qc_sb_append_json_string(sb, dates_opt[s - 1]);
        }
        qc_sb_append(sb, ",\"expected_price\":");
        qc_sb_append_json_number(sb, p->forecast_expected[s]);
        qc_sb_append(sb, ",\"pct_change\":");
        qc_sb_append_json_number(sb, p->forecast_pct[s]);
        qc_sb_append(sb, ",\"lower_90_cone\":");
        qc_sb_append_json_number(sb, p->cone_p5[s]);
        qc_sb_append(sb, ",\"lower_50_cone\":");
        qc_sb_append_json_number(sb, p->cone_p25[s]);
        qc_sb_append(sb, ",\"upper_50_cone\":");
        qc_sb_append_json_number(sb, p->cone_p75[s]);
        qc_sb_append(sb, ",\"upper_90_cone\":");
        qc_sb_append_json_number(sb, p->cone_p95[s]);
        double hs = 0.95 - (double)s * 0.04;
        if (hs < 0.35) hs = 0.35;
        hs = rint(hs * 100.0) / 100.0;
        qc_sb_append(sb, ",\"heuristic_score\":");
        qc_sb_append_json_number(sb, hs);
        qc_sb_append(sb, "}");
    }
    qc_sb_append(sb, "],\"monte_carlo_cone\":{\"steps\":[");
    for (int s = 0; s <= horizon; ++s) { if (s) qc_sb_append(sb, ","); qc_sb_appendf(sb, "%d", s); }
#define EMIT_PATH(name, arr) do { \
    qc_sb_append(sb, "],\"" name "\":["); \
    for (int _s = 0; _s <= horizon; ++_s) { if (_s) qc_sb_append(sb, ","); qc_sb_append_json_number(sb, (arr)[_s]); } \
    } while (0)
    qc_sb_append(sb, "],\"p5\":[");
    for (int s = 0; s <= horizon; ++s) { if (s) qc_sb_append(sb, ","); qc_sb_append_json_number(sb, p->cone_p5[s]); }
    qc_sb_append(sb, "],\"p25\":[");
    for (int s = 0; s <= horizon; ++s) { if (s) qc_sb_append(sb, ","); qc_sb_append_json_number(sb, p->cone_p25[s]); }
    qc_sb_append(sb, "],\"p50\":[");
    for (int s = 0; s <= horizon; ++s) { if (s) qc_sb_append(sb, ","); qc_sb_append_json_number(sb, p->cone_p50[s]); }
    qc_sb_append(sb, "],\"p75\":[");
    for (int s = 0; s <= horizon; ++s) { if (s) qc_sb_append(sb, ","); qc_sb_append_json_number(sb, p->cone_p75[s]); }
    qc_sb_append(sb, "],\"p95\":[");
    for (int s = 0; s <= horizon; ++s) { if (s) qc_sb_append(sb, ","); qc_sb_append_json_number(sb, p->cone_p95[s]); }
    EMIT_PATH("base_path", p->base_path);
    EMIT_PATH("ou_path", p->ou_path);
    EMIT_PATH("momentum_path", p->momentum_path);
#undef EMIT_PATH
    qc_sb_append(sb, "]},\"threshold_confidences\":null,\"timeframe_snapshots\":null");
    qc_sb_append(sb, ",\"technical_indicators\":{\"rsi\":");
    qc_sb_append_json_number(sb, p->tech_rsi);
    qc_sb_append(sb, ",\"macd_hist\":");
    qc_sb_append_json_number(sb, p->tech_macd_hist);
    qc_sb_appendf(sb, ",\"ttm_squeeze\":%s,\"ema_9\":", p->tech_ttm_squeeze ? "true" : "false");
    qc_sb_append_json_number(sb, p->tech_ema9);
    qc_sb_append(sb, ",\"ema_21\":");
    qc_sb_append_json_number(sb, p->tech_ema21);
    qc_sb_append(sb, ",\"ema_50\":");
    qc_sb_append_json_number(sb, p->tech_ema50);
    qc_sb_append(sb, ",\"bb_upper\":");
    qc_sb_append_json_number(sb, p->tech_bb_upper);
    qc_sb_append(sb, ",\"bb_lower\":");
    qc_sb_append_json_number(sb, p->tech_bb_lower);
    qc_sb_append(sb, "}}");
}

static int prediction_envelope(const qc_app_t *app, const char *symbol, int horizon,
                               qc_sb_t *sb) {
    size_t n = 0;
    qc_bar_t *bars = load_symbol_bars(app, symbol, &n);
    if (bars == NULL) {
        qc_sb_append(sb, "{\"error\":\"No usable data for ");
        qc_sb_append(sb, symbol);
        qc_sb_append(sb, "\"}");
        return 0;
    }
    if (n < 20) {
        free(bars);
        qc_sb_append(sb, "{\"error\":\"Insufficient clean data for predictions\"}");
        return 0;
    }
    qc_prediction_t pred;
    if (qc_analyze_and_predict(bars, n, horizon, 1000, &pred) != 0) {
        free(bars);
        qc_sb_append(sb, "{\"error\":\"Could not build prediction\"}");
        return 0;
    }
    /* Future calendar dates starting the day after the last bar. */
    char future[QC_PRED_MAX_HORIZON][12];
    for (int i = 0; i < horizon; ++i)
        date_str(bars[n - 1].timestamp_ns + (int64_t)(i + 1) * 86400LL * 1000000000LL, future[i]);
    qc_sb_append(sb, "{\"symbol\":");
    qc_sb_append_json_string(sb, symbol);
    qc_sb_append(sb, ",\"period\":\"1y\",\"interval\":\"1d\",\"historical\":{\"dates\":[");
    const size_t start = n > 60 ? n - 60 : 0;
    char d[12];
    for (size_t i = start; i < n; ++i) {
        if (i > start) qc_sb_append(sb, ",");
        date_str(bars[i].timestamp_ns, d);
        qc_sb_append_json_string(sb, d);
    }
    qc_sb_append(sb, "],\"open\":[");
    for (size_t i = start; i < n; ++i) { if (i > start) qc_sb_append(sb, ","); qc_sb_append_json_number(sb, bars[i].open); }
    qc_sb_append(sb, "],\"high\":[");
    for (size_t i = start; i < n; ++i) { if (i > start) qc_sb_append(sb, ","); qc_sb_append_json_number(sb, bars[i].high); }
    qc_sb_append(sb, "],\"low\":[");
    for (size_t i = start; i < n; ++i) { if (i > start) qc_sb_append(sb, ","); qc_sb_append_json_number(sb, bars[i].low); }
    qc_sb_append(sb, "],\"close\":[");
    for (size_t i = start; i < n; ++i) { if (i > start) qc_sb_append(sb, ","); qc_sb_append_json_number(sb, bars[i].close); }
    qc_sb_append(sb, "],\"volume\":[");
    for (size_t i = start; i < n; ++i) { if (i > start) qc_sb_append(sb, ","); qc_sb_append_json_number(sb, bars[i].volume); }
    qc_sb_append(sb, "]},\"future_dates\":[");
    for (int i = 0; i < horizon; ++i) { if (i) qc_sb_append(sb, ","); qc_sb_append_json_string(sb, future[i]); }
    qc_sb_append(sb, "],\"prediction\":");
    emit_prediction_json(sb, &pred, future, horizon);
    qc_sb_append(sb, "}");
    free(bars);
    return 0;
}

static int h_predictions(void *ctx, const qc_http_request_t *req, qc_http_response_t *res) {
    const char *raw = qc_http_param(req, 0);
    if (!qc_api_valid_symbol(raw)) {
        qc_http_res_error(res, 404, "Not Found");
        return 0;
    }
    char sym[QC_MAX_SYMBOL];
    qc_api_upper_symbol(raw, sym);
    qc_sb_t sb;
    qc_sb_init(&sb);
    if (prediction_envelope(ctx, sym, 10, &sb) != 0) {
        qc_sb_free(&sb);
        qc_http_res_error(res, 500, "Out of memory");
        return 0;
    }
    qc_api_reply(res, 200, &sb);
    return 0;
}

static int h_predictions_advanced(void *ctx, const qc_http_request_t *req, qc_http_response_t *res) {
    const char *raw = qc_http_param(req, 0);
    if (!qc_api_valid_symbol(raw)) {
        qc_http_res_error(res, 404, "Not Found");
        return 0;
    }
    char sym[QC_MAX_SYMBOL];
    qc_api_upper_symbol(raw, sym);
    long horizon = qc_http_query_long(req, "horizon", 10, 1, 200);
    if (horizon > QC_PRED_MAX_HORIZON) horizon = QC_PRED_MAX_HORIZON;
    qc_sb_t sb;
    qc_sb_init(&sb);
    if (prediction_envelope(ctx, sym, (int)horizon, &sb) != 0) {
        qc_sb_free(&sb);
        qc_http_res_error(res, 500, "Out of memory");
        return 0;
    }
    qc_api_reply(res, 200, &sb);
    return 0;
}

static int h_predictions_review(void *ctx, const qc_http_request_t *req, qc_http_response_t *res) {
    qc_app_t *app = ctx;
    const char *raw = qc_http_param(req, 0);
    if (!qc_api_valid_symbol(raw)) {
        qc_http_res_error(res, 404, "Not Found");
        return 0;
    }
    char sym[QC_MAX_SYMBOL];
    qc_api_upper_symbol(raw, sym);
    long bars_q = qc_http_query_long(req, "bars", 40, 1, 500);
    size_t n = 0;
    qc_bar_t *bars = load_symbol_bars(app, sym, &n);
    qc_sb_t sb;
    qc_sb_init(&sb);
    if (bars == NULL) {
        qc_sb_append(&sb, "{\"error\":\"No usable data for ");
        qc_sb_append(&sb, sym);
        qc_sb_append(&sb, "\"}");
        qc_api_reply(res, 200, &sb);
        return 0;
    }
    qc_review_t rev;
    if (qc_review_predictions(bars, n, (int)bars_q, 5, &rev) != 0) {
        qc_sb_appendf(&sb, "{\"error\":\"Insufficient historical bars (%zu) for a %ld-bar walk-forward review.\"}",
                      n, bars_q);
        free(bars);
        qc_api_reply(res, 200, &sb);
        return 0;
    }
    qc_sb_append(&sb, "{\"symbol\":");
    qc_sb_append_json_string(&sb, sym);
    qc_sb_append(&sb, ",\"interval\":\"1d\",\"period\":\"1y\",\"total_evaluations\":");
    qc_sb_appendf(&sb, "%d,\"directional_hit_rate_pct\":", rev.total_evaluations);
    qc_sb_append_json_number(&sb, rev.directional_hit_rate_pct);
    qc_sb_append(&sb, ",\"mae\":");
    qc_sb_append_json_number(&sb, rev.mae);
    qc_sb_append(&sb, ",\"rmse\":");
    qc_sb_append_json_number(&sb, rev.rmse);
    qc_sb_append(&sb, ",\"mape_pct\":");
    qc_sb_append_json_number(&sb, rev.mape_pct);
    qc_sb_append(&sb, ",\"model_grade\":");
    qc_sb_append_json_string(&sb, rev.model_grade);
    qc_sb_append(&sb, ",\"quality_status\":");
    qc_sb_append_json_string(&sb, rev.quality_status);
    qc_sb_append(&sb, ",\"performance_comparison\":{\"strategy_cumulative_return_pct\":");
    qc_sb_append_json_number(&sb, rev.strategy_cumulative_return_pct);
    qc_sb_append(&sb, ",\"buy_and_hold_return_pct\":");
    qc_sb_append_json_number(&sb, rev.buy_and_hold_return_pct);
    qc_sb_append(&sb, ",\"alpha_over_benchmark_pct\":");
    qc_sb_append_json_number(&sb, rev.alpha_over_benchmark_pct);
    qc_sb_append(&sb, ",\"equity_curve\":[],\"final_equity\":");
    qc_sb_append_json_number(&sb, rev.final_equity);
    qc_sb_appendf(&sb, ",\"equity_points\":%d},\"recent_audit_samples\":[", rev.equity_points);
    for (int i = 0; i < rev.n_samples; ++i) {
        const qc_review_eval_t *e = &rev.samples[i];
        if (i) qc_sb_append(&sb, ",");
        qc_sb_appendf(&sb, "{\"bar_index\":%d,\"anchor_price\":", e->bar_index);
        qc_sb_append_json_number(&sb, e->anchor_price);
        qc_sb_append(&sb, ",\"predicted_price\":");
        qc_sb_append_json_number(&sb, e->predicted_price);
        qc_sb_append(&sb, ",\"actual_price\":");
        qc_sb_append_json_number(&sb, e->actual_price);
        qc_sb_appendf(&sb, ",\"predicted_dir\":\"%s\",\"actual_dir\":\"%s\",\"hit\":%s",
                      e->predicted_up ? "UP" : "DOWN", e->actual_up ? "UP" : "DOWN",
                      e->hit ? "true" : "false");
        qc_sb_append(&sb, ",\"abs_error\":");
        qc_sb_append_json_number(&sb, e->abs_error);
        qc_sb_append(&sb, ",\"pct_error\":");
        qc_sb_append_json_number(&sb, e->pct_error);
        qc_sb_append(&sb, "}");
    }
    qc_sb_append(&sb, "],\"historical_forecast_overlays\":[");
    for (int i = 0; i < rev.n_overlays; ++i) {
        const qc_review_overlay_t *o = &rev.overlays[i];
        if (i) qc_sb_append(&sb, ",");
        qc_sb_appendf(&sb, "{\"anchor_idx\":%d,\"horizon\":%d,\"anchor_price\":", o->anchor_idx, o->horizon);
        qc_sb_append_json_number(&sb, o->anchor_price);
        qc_sb_append(&sb, ",\"predicted_path\":[");
        for (int k = 0; k <= o->horizon; ++k) { if (k) qc_sb_append(&sb, ","); qc_sb_append_json_number(&sb, o->predicted_path[k]); }
        qc_sb_append(&sb, "],\"actual_path\":[");
        for (int k = 0; k <= o->horizon; ++k) { if (k) qc_sb_append(&sb, ","); qc_sb_append_json_number(&sb, o->actual_path[k]); }
        qc_sb_append(&sb, "],\"regime_at_time\":");
        qc_sb_append_json_string(&sb, o->regime_at_time);
        qc_sb_appendf(&sb, ",\"hit\":%s}", o->hit ? "true" : "false");
    }
    qc_sb_append(&sb, "]}");
    free(bars);
    qc_api_reply(res, 200, &sb);
    return 0;
}

static int h_screener(void *ctx, const qc_http_request_t *req, qc_http_response_t *res) {
    (void)req;
    qc_app_t *app = ctx;
    char syms[64][QC_MAX_SYMBOL];
    int n = qc_api_symbols(app, syms, 64);
    if (n == 0) {
        const char *defaults[] = {"SPY", "QQQ", "IWM", "GLD", "TLT", "BTC-USD", "ETH-USD"};
        n = 7;
        for (int i = 0; i < n; ++i) snprintf(syms[i], QC_MAX_SYMBOL, "%s", defaults[i]);
    }
    if (n > 15) n = 15;
    typedef struct {
        char symbol[QC_MAX_SYMBOL];
        double current_price, expected_move, bull_target, bull_prob, bear_target, bear_prob;
        double risk_reward, hurst, vol_ann;
        char regime[24], bias[24], action[24];
        int conviction;
    } row_t;
    row_t rows[15];
    int nr = 0;
    for (int i = 0; i < n; ++i) {
        size_t bn = 0;
        qc_bar_t *bars = load_symbol_bars(app, syms[i], &bn);
        if (bars == NULL) continue;
        if (bn < 25) { free(bars); continue; }
        qc_prediction_t p;
        if (qc_analyze_and_predict(bars, bn, 5, 200, &p) == 0) {
            row_t *r = &rows[nr++];
            memset(r, 0, sizeof(*r));
            snprintf(r->symbol, sizeof(r->symbol), "%.15s", syms[i]);
            r->current_price = p.current_price;
            snprintf(r->regime, sizeof(r->regime), "%s", p.regime);
            snprintf(r->bias, sizeof(r->bias), "%s", p.bias);
            snprintf(r->action, sizeof(r->action), "%s", p.action);
            r->conviction = p.conviction;
            r->expected_move = p.base_move_pct;
            r->bull_target = p.bull_target;
            r->bull_prob = p.bull_prob_pct;
            r->bear_target = p.bear_target;
            r->bear_prob = p.bear_prob_pct;
            r->risk_reward = p.rr_ratio;
            r->hurst = p.hurst;
            r->vol_ann = p.annualized_volatility_pct;
        }
        free(bars);
    }
    /* Sort by conviction desc, then abs(expected_move) desc. */
    for (int a = 0; a < nr; ++a) {
        for (int b = a + 1; b < nr; ++b) {
            if (rows[b].conviction > rows[a].conviction ||
                (rows[b].conviction == rows[a].conviction &&
                 fabs(rows[b].expected_move) > fabs(rows[a].expected_move))) {
                row_t tmp = rows[a];
                rows[a] = rows[b];
                rows[b] = tmp;
            }
        }
    }
    qc_sb_t sb;
    qc_sb_init(&sb);
    qc_sb_append(&sb, "[");
    for (int i = 0; i < nr; ++i) {
        const row_t *r = &rows[i];
        if (i) qc_sb_append(&sb, ",");
        qc_sb_append(&sb, "{\"symbol\":");
        qc_sb_append_json_string(&sb, r->symbol);
        qc_sb_append(&sb, ",\"current_price\":");
        qc_sb_append_json_number(&sb, r->current_price);
        qc_sb_append(&sb, ",\"regime\":");
        qc_sb_append_json_string(&sb, r->regime);
        qc_sb_append(&sb, ",\"bias\":");
        qc_sb_append_json_string(&sb, r->bias);
        qc_sb_append(&sb, ",\"action\":");
        qc_sb_append_json_string(&sb, r->action);
        qc_sb_appendf(&sb, ",\"conviction\":%d", r->conviction);
        qc_sb_append(&sb, ",\"expected_move_pct\":");
        qc_sb_append_json_number(&sb, r->expected_move);
        qc_sb_append(&sb, ",\"bull_target\":");
        qc_sb_append_json_number(&sb, r->bull_target);
        qc_sb_append(&sb, ",\"bull_prob_pct\":");
        qc_sb_append_json_number(&sb, r->bull_prob);
        qc_sb_append(&sb, ",\"bear_target\":");
        qc_sb_append_json_number(&sb, r->bear_target);
        qc_sb_append(&sb, ",\"bear_prob_pct\":");
        qc_sb_append_json_number(&sb, r->bear_prob);
        qc_sb_append(&sb, ",\"risk_reward\":");
        qc_sb_append_json_number(&sb, r->risk_reward);
        qc_sb_append(&sb, ",\"hurst\":");
        qc_sb_append_json_number(&sb, r->hurst);
        qc_sb_append(&sb, ",\"volatility_ann\":");
        qc_sb_append_json_number(&sb, r->vol_ann);
        qc_sb_append(&sb, "}");
    }
    qc_sb_append(&sb, "]");
    qc_api_reply(res, 200, &sb);
    return 0;
}

static int h_signals(void *ctx, const qc_http_request_t *req, qc_http_response_t *res) {
    (void)req;
    qc_app_t *app = ctx;
    char syms[64][QC_MAX_SYMBOL];
    int n = qc_api_symbols(app, syms, 64);
    if (n > 15) n = 15;
    typedef struct { char symbol[QC_MAX_SYMBOL]; char date[12]; char type[6]; double price; } sig_t;
    sig_t sigs[300];
    int ns = 0;
    for (int i = 0; i < n; ++i) {
        size_t bn = 0;
        qc_bar_t *bars = load_symbol_bars(app, syms[i], &bn);
        if (bars == NULL) continue;
        double *prices = calloc(bn, sizeof(double));
        double *zs = calloc(bn, sizeof(double));
        if (prices == NULL || zs == NULL) {
            free(prices); free(zs); free(bars);
            continue;
        }
        for (size_t k = 0; k < bn; ++k) prices[k] = bars[k].close;
        qc_rolling_zscore(prices, bn, 50, zs);
        sig_t local[3];
        int nl = 0;
        for (size_t k = 0; k < bn; ++k) {
            if (!isfinite(zs[k])) continue;
            if (zs[k] == 0.0 && k < 50) continue;
            const char *type = zs[k] > 2.0 ? "SELL" : (zs[k] < -2.0 ? "BUY" : NULL);
            if (type == NULL) continue;
            if (nl == 3) {
                memmove(&local[0], &local[1], 2 * sizeof(sig_t));
                --nl;
            }
            memset(&local[nl], 0, sizeof(sig_t));
            snprintf(local[nl].symbol, sizeof(local[nl].symbol), "%.15s", syms[i]);
            date_str(bars[k].timestamp_ns, local[nl].date);
            snprintf(local[nl].type, sizeof(local[nl].type), "%s", type);
            local[nl].price = prices[k];
            ++nl;
        }
        for (int k = 0; k < nl && ns < 300; ++k) sigs[ns++] = local[k];
        free(prices); free(zs); free(bars);
    }
    /* Sort by date descending. */
    for (int a = 0; a < ns; ++a) {
        for (int b = a + 1; b < ns; ++b) {
            if (strcmp(sigs[b].date, sigs[a].date) > 0) {
                sig_t tmp = sigs[a];
                sigs[a] = sigs[b];
                sigs[b] = tmp;
            }
        }
    }
    if (ns > 20) ns = 20;
    qc_sb_t sb;
    qc_sb_init(&sb);
    qc_sb_append(&sb, "[");
    for (int i = 0; i < ns; ++i) {
        if (i) qc_sb_append(&sb, ",");
        qc_sb_append(&sb, "{\"symbol\":");
        qc_sb_append_json_string(&sb, sigs[i].symbol);
        qc_sb_append(&sb, ",\"date\":");
        qc_sb_append_json_string(&sb, sigs[i].date);
        qc_sb_append(&sb, ",\"type\":");
        qc_sb_append_json_string(&sb, sigs[i].type);
        qc_sb_append(&sb, ",\"price\":");
        qc_sb_append_json_number(&sb, sigs[i].price);
        qc_sb_append(&sb, "}");
    }
    qc_sb_append(&sb, "]");
    qc_api_reply(res, 200, &sb);
    return 0;
}

static int h_performance(void *ctx, const qc_http_request_t *req, qc_http_response_t *res) {
    (void)req;
    qc_app_t *app = ctx;
    if (!app->broker_ok) {
        qc_api_degraded(res, "Performance", "Paper ledger unavailable.",
                        "\"trades_executed\":null,\"open_positions\":null,\"net_pnl\":null,"
                        "\"avg_slippage_bps\":null,"
                        "\"message\":\"Paper ledger unavailable.\"");
        return 0;
    }
    qc_ledger_state_t st;
    if (qc_ledger_get_state(&app->broker.ledger, &st) != 0) {
        qc_api_degraded(res, "Performance", "Paper ledger read failed.",
                        "\"trades_executed\":null,\"open_positions\":null,\"net_pnl\":null,"
                        "\"avg_slippage_bps\":null,"
                        "\"message\":\"Paper ledger read failed.\"");
        return 0;
    }
    double basis = 0.0;
    for (size_t i = 0; i < st.n_positions; ++i) basis += st.positions[i].qty * st.positions[i].avg_cost;
    const int trades = qc_ledger_trade_count(&app->broker.ledger);
    double avg = 0.0;
    int slip_count = 0;
    const int has_slip = qc_ledger_avg_slippage(&app->broker.ledger, &avg, &slip_count) == 0 && slip_count > 0;
    qc_sb_t sb;
    qc_sb_init(&sb);
    char iso[40];
    qc_api_iso_now(iso, sizeof(iso));
    qc_sb_appendf(&sb, "{\"trades_executed\":%d,\"open_positions\":%zu,\"net_pnl\":", trades, st.n_positions);
    qc_sb_append_json_number(&sb, rint((st.cash + basis - st.initial_cash) * 100.0) / 100.0);
    qc_sb_append(&sb, ",\"avg_slippage_bps\":");
    if (has_slip) qc_sb_append_json_number(&sb, rint(avg * 100.0) / 100.0);
    else qc_sb_append(&sb, "null");
    qc_sb_append(&sb,
                 ",\"message\":\"Measured from the paper ledger. Win rate and Sharpe are not "
                 "computed from ledger fills.\"}");
    (void)iso;
    qc_api_reply(res, 200, &sb);
    return 0;
}

/* ---------- Broker / paper trading ---------- */

static void emit_ledger_state(qc_sb_t *sb, const qc_ledger_state_t *st) {
    qc_sb_append(sb, "{\"cash\":");
    qc_sb_append_json_number(sb, st->cash);
    qc_sb_append(sb, ",\"initial_cash\":");
    qc_sb_append_json_number(sb, st->initial_cash);
    qc_sb_append(sb, ",\"positions\":[");
    for (size_t i = 0; i < st->n_positions; ++i) {
        if (i) qc_sb_append(sb, ",");
        qc_sb_append(sb, "[");
        qc_sb_append_json_string(sb, st->positions[i].symbol);
        qc_sb_append(sb, ",");
        qc_sb_append_json_number(sb, st->positions[i].qty);
        qc_sb_append(sb, ",");
        qc_sb_append_json_number(sb, st->positions[i].avg_cost);
        qc_sb_append(sb, "]");
    }
    qc_sb_append(sb, "]}");
}

static void emit_trades(qc_sb_t *sb, const qc_trade_row_t *rows, size_t n) {
    qc_sb_append(sb, "[");
    for (size_t i = 0; i < n; ++i) {
        if (i) qc_sb_append(sb, ",");
        qc_sb_append(sb, "[");
        qc_sb_append_json_string(sb, rows[i].ts);
        qc_sb_append(sb, ",");
        qc_sb_append_json_string(sb, rows[i].symbol);
        qc_sb_append(sb, ",");
        qc_sb_append_json_string(sb, rows[i].side);
        qc_sb_append(sb, ",");
        qc_sb_append_json_number(sb, rows[i].qty);
        qc_sb_append(sb, ",");
        qc_sb_append_json_number(sb, rows[i].price);
        qc_sb_append(sb, ",");
        qc_sb_append_json_number(sb, rows[i].slippage_bps);
        qc_sb_append(sb, ",");
        qc_sb_append_json_number(sb, rows[i].commission);
        qc_sb_append(sb, "]");
    }
    qc_sb_append(sb, "]");
}

static int h_paper_state(void *ctx, const qc_http_request_t *req, qc_http_response_t *res) {
    (void)req;
    qc_app_t *app = ctx;
    if (!app->broker_ok) {
        qc_api_degraded(res, "Paper broker", NULL,
                        "\"state\":{\"cash\":0,\"initial_cash\":0,\"positions\":[]},\"trades\":[]");
        return 0;
    }
    qc_ledger_state_t st;
    if (qc_ledger_get_state(&app->broker.ledger, &st) != 0) {
        qc_api_degraded(res, "Paper broker", "Paper ledger read failed.",
                        "\"state\":{\"cash\":0,\"initial_cash\":0,\"positions\":[]},\"trades\":[]");
        return 0;
    }
    qc_trade_row_t trades[20];
    size_t nt = 0;
    qc_ledger_recent_trades(&app->broker.ledger, 20, trades, 20, &nt);
    qc_sb_t sb;
    qc_sb_init(&sb);
    qc_sb_append(&sb, "{\"state\":");
    emit_ledger_state(&sb, &st);
    qc_sb_append(&sb, ",\"trades\":");
    emit_trades(&sb, trades, nt);
    qc_sb_append(&sb, "}");
    qc_api_reply(res, 200, &sb);
    return 0;
}

static void emit_order_result(qc_sb_t *sb, const qc_order_result_t *r) {
    qc_sb_append(sb, "{\"status\":");
    qc_sb_append_json_string(sb, r->status);
    qc_sb_append(sb, ",\"symbol\":");
    qc_sb_append_json_string(sb, r->symbol);
    qc_sb_append(sb, ",\"side\":");
    qc_sb_append_json_string(sb, r->side);
    qc_sb_append(sb, ",\"qty\":");
    qc_sb_append_json_number(sb, r->qty);
    if (strcmp(r->status, "FILLED") == 0) {
        qc_sb_append(sb, ",\"fill_price\":");
        qc_sb_append_json_number(sb, r->fill_price);
        qc_sb_append(sb, ",\"slippage_bps\":");
        qc_sb_append_json_number(sb, r->slippage_bps);
        qc_sb_append(sb, ",\"commission\":");
        qc_sb_append_json_number(sb, r->commission);
        qc_sb_append(sb, ",\"theoretical_price\":");
        qc_sb_append_json_number(sb, r->theoretical_price);
        qc_sb_append(sb, ",\"price_source\":");
        qc_sb_append_json_string(sb, r->price_source);
        qc_sb_append(sb, ",\"risk_check\":");
        qc_sb_append_json_string(sb, r->risk_check);
    } else {
        qc_sb_append(sb, ",\"reason\":");
        qc_sb_append_json_string(sb, r->reason);
        qc_sb_append(sb, ",\"detail\":");
        qc_sb_append_json_string(sb, r->detail);
        if (r->risk_check[0] != '\0') {
            qc_sb_append(sb, ",\"risk_check\":");
            qc_sb_append_json_string(sb, r->risk_check);
        }
    }
    qc_sb_append(sb, "}");
}

static int paper_order_impl(const qc_app_t *app, const qc_http_request_t *req,
                            qc_http_response_t *res, const char *algo_override) {
    if (!app->broker_ok) {
        qc_api_degraded(res, "Paper broker", NULL,
                        "\"status\":\"REJECTED\",\"reason\":\"Broker unavailable\"");
        return 0;
    }
    char symbol[64], side[16], algo[16], err[160];
    double qty = 0.0;
    if (qc_api_parse_order(req->body, symbol, side, &qty, algo, err, sizeof(err)) != 0) {
        qc_http_res_error(res, 422, err);
        return 0;
    }
    if (algo_override != NULL) snprintf(algo, sizeof(algo), "%s", algo_override);
    qc_order_result_t r;
    if (qc_broker_submit_order((qc_paper_broker_t *)&app->broker, symbol, side, qty, algo, 0, 0.0,
                               0, &r) != 0) {
        qc_http_res_error(res, 500, "Order processing failed");
        return 0;
    }
    qc_sb_t sb;
    qc_sb_init(&sb);
    emit_order_result(&sb, &r);
    qc_api_reply(res, 200, &sb);
    return 0;
}

static int h_paper_order(void *ctx, const qc_http_request_t *req, qc_http_response_t *res) {
    if (qc_api_control(req, res) != 0) return 0;
    return paper_order_impl(ctx, req, res, NULL);
}

static int h_paper_reset(void *ctx, const qc_http_request_t *req, qc_http_response_t *res) {
    if (qc_api_control(req, res) != 0) return 0;
    qc_app_t *app = ctx;
    if (!app->broker_ok) {
        qc_api_degraded(res, "Paper broker", NULL, "\"status\":\"ERROR\"");
        return 0;
    }
    qc_ledger_reset(&app->broker.ledger);
    qc_http_res_json(res, 200, "{\"status\":\"RESET\"}");
    return 0;
}

static void flag_path(const qc_app_t *app, const char *name, char *out, size_t cap) {
    snprintf(out, cap, "%s/%s", app->data_dir, name);
}

static int h_autopilot_engage(void *ctx, const qc_http_request_t *req, qc_http_response_t *res) {
    if (qc_api_control(req, res) != 0) return 0;
    qc_app_t *app = ctx;
    char path[640];
    flag_path(app, "autopilot.flag", path, sizeof(path));
    if (qc_api_write_atomic(path, "ACTIVE") != 0) {
        qc_http_res_error(res, 500, "Could not write flag");
        return 0;
    }
    qc_http_res_json(res, 200, "{\"status\":\"ENGAGED\"}");
    return 0;
}

static int h_autopilot_disengage(void *ctx, const qc_http_request_t *req, qc_http_response_t *res) {
    if (qc_api_control(req, res) != 0) return 0;
    qc_app_t *app = ctx;
    char path[640];
    flag_path(app, "autopilot.flag", path, sizeof(path));
    remove(path);
    qc_http_res_json(res, 200, "{\"status\":\"DISENGAGED\"}");
    return 0;
}

static int h_autopilot_status(void *ctx, const qc_http_request_t *req, qc_http_response_t *res) {
    (void)req;
    qc_app_t *app = ctx;
    char path[640];
    flag_path(app, "autopilot.flag", path, sizeof(path));
    struct stat st;
    const int active = stat(path, &st) == 0;
    qc_http_res_json(res, 200, active ? "{\"active\":true}" : "{\"active\":false}");
    return 0;
}

static int h_alpaca_config(void *ctx, const qc_http_request_t *req, qc_http_response_t *res) {
    (void)ctx;
    if (qc_api_control(req, res) != 0) return 0;
    char key_id[256], secret[512], base_url[128];
    if (req->body == NULL || !qc_json_get_string(req->body, "key_id", key_id, sizeof(key_id)) ||
        !qc_json_get_string(req->body, "secret_key", secret, sizeof(secret)) ||
        key_id[0] == '\0' || secret[0] == '\0') {
        qc_http_res_error(res, 422, "key_id and secret_key are required");
        return 0;
    }
    if (!qc_json_get_string(req->body, "base_url", base_url, sizeof(base_url)))
        snprintf(base_url, sizeof(base_url), "https://paper-api.alpaca.markets");
    if (strcmp(base_url, "https://paper-api.alpaca.markets") != 0) {
        qc_http_res_error(res, 422, "base_url must be https://paper-api.alpaca.markets");
        return 0;
    }
    qc_api_degraded(res, "Alpaca broker", NULL, "\"status\":\"ERROR\"");
    return 0;
}

static int h_alpaca_status(void *ctx, const qc_http_request_t *req, qc_http_response_t *res) {
    (void)ctx; (void)req;
    qc_http_res_json(res, 200, "{\"configured\":false}");
    return 0;
}

static int h_alpaca_order(void *ctx, const qc_http_request_t *req, qc_http_response_t *res) {
    (void)ctx;
    if (qc_api_control(req, res) != 0) return 0;
    qc_api_degraded(res, "Alpaca broker", NULL,
                    "\"status\":\"REJECTED\",\"reason\":\"Alpaca broker unavailable\"");
    return 0;
}

/* ---------- Ops / CIO ---------- */

static int h_cio_metrics(void *ctx, const qc_http_request_t *req, qc_http_response_t *res) {
    (void)req;
    qc_app_t *app = ctx;
    char veto_path[640];
    flag_path(app, "veto_count.json", veto_path, sizeof(veto_path));
    qc_cio_metrics_t m;
    qc_cio_metrics(app->broker_ok ? &app->broker.ledger : NULL, veto_path, &m);
    qc_sb_t sb;
    qc_sb_init(&sb);
    qc_sb_append(&sb, "{\"total_pnl\":");
    qc_sb_append_json_number(&sb, m.total_pnl);
    qc_sb_append(&sb, ",\"avg_slippage_bps\":");
    if (m.has_avg_slippage) qc_sb_append_json_number(&sb, m.avg_slippage_bps);
    else qc_sb_append(&sb, "null");
    qc_sb_appendf(&sb, ",\"vetoes_triggered\":%d,\"capital_protected\":null,\"execution_alpha_bps\":null,"
                  "\"sharpe_30d\":null,\"trades_executed\":%d,\"unavailable\":[\"capital_protected\","
                  "\"execution_alpha_bps\",\"sharpe_30d\"],\"notes\":",
                  m.vetoes_triggered, m.trades_executed);
    qc_sb_append_json_string(&sb, QC_CIO_NOTES);
    if (!app->broker_ok) {
        qc_sb_append(&sb, ",\"error\":");
        qc_sb_append_json_string(&sb, m.error[0] ? m.error : "Broker unavailable");
        qc_api_reply(res, 503, &sb);
        return 0;
    }
    if (m.error[0] != '\0') {
        qc_sb_append(&sb, ",\"error\":");
        qc_sb_append_json_string(&sb, m.error);
        qc_api_reply(res, 503, &sb);
        return 0;
    }
    qc_sb_append(&sb, "}");
    qc_api_reply(res, 200, &sb);
    return 0;
}

static int h_kill_switch(void *ctx, const qc_http_request_t *req, qc_http_response_t *res) {
    if (qc_api_control(req, res) != 0) return 0;
    qc_app_t *app = ctx;
    char path[640];
    flag_path(app, "surveillance_halt.flag", path, sizeof(path));
    if (qc_api_write_atomic(path, "MANUAL_KILL_SWITCH") != 0) {
        qc_http_res_error(res, 500, "Could not write flag");
        return 0;
    }
    qc_http_res_json(res, 200, "{\"status\":\"HALTED\"}");
    return 0;
}

static int h_ops_reset(void *ctx, const qc_http_request_t *req, qc_http_response_t *res) {
    if (qc_api_control(req, res) != 0) return 0;
    qc_app_t *app = ctx;
    char path[640];
    flag_path(app, "surveillance_halt.flag", path, sizeof(path));
    remove(path);
    qc_http_res_json(res, 200, "{\"status\":\"RESET\"}");
    return 0;
}

static int h_start_surveillance(void *ctx, const qc_http_request_t *req, qc_http_response_t *res) {
    if (qc_api_control(req, res) != 0) return 0;
    qc_app_t *app = ctx;
    qc_sb_t sb;
    qc_sb_init(&sb);
    if (qc_supervisor_start(app->root, app->data_dir, "surveillance") == 0) {
        qc_sb_append(&sb, "{\"status\":\"STARTED\",\"message\":\"Surveillance loop started.\"}");
    } else {
        qc_sb_append(&sb, "{\"status\":\"ERROR\",\"message\":\"Failed to start surveillance.\"}");
    }
    qc_api_reply(res, 200, &sb);
    return 0;
}

static int h_ledger_verify(void *ctx, const qc_http_request_t *req, qc_http_response_t *res) {
    (void)req;
    qc_app_t *app = ctx;
    char path[640];
    flag_path(app, "audit_ledger.bin", path, sizeof(path));
    struct stat st;
    if (stat(path, &st) != 0) {
        qc_http_res_json(res, 200, "{\"valid\":false,\"msg\":\"No ledger found\",\"entries\":0}");
        return 0;
    }
    nexus_ledger_report_t rep;
    nexus_ledger_verify_file(path, &rep);
    qc_sb_t sb;
    qc_sb_init(&sb);
    char seed[20], head[20];
    snprintf(seed, sizeof(seed), "%016llx", (unsigned long long)NEXUS_LEDGER_SEED);
    qc_sb_appendf(&sb, "{\"valid\":%s,\"msg\":\"%s\",\"entries\":%llu,\"first_seq\":",
                  rep.valid ? "true" : "false",
                  rep.valid ? "Chain verified." : "Chain has anomalies.",
                  (unsigned long long)rep.entries);
    if (rep.has_first_seq) qc_sb_appendf(&sb, "%llu", (unsigned long long)rep.first_seq);
    else qc_sb_append(&sb, "null");
    qc_sb_append(&sb, ",\"last_seq\":");
    if (rep.has_last_seq) qc_sb_appendf(&sb, "%llu", (unsigned long long)rep.last_seq);
    else qc_sb_append(&sb, "null");
    qc_sb_append(&sb, ",\"head\":");
    if (rep.has_head) {
        snprintf(head, sizeof(head), "%016llx", (unsigned long long)rep.head);
        qc_sb_append_json_string(&sb, head);
    } else {
        qc_sb_append(&sb, "null");
    }
    qc_sb_append(&sb, ",\"seed\":");
    qc_sb_append_json_string(&sb, seed);
    qc_sb_appendf(&sb, ",\"restarts\":%llu,\"rotations\":%llu,\"chain_breaks\":%llu,\"diagnosis\":",
                  (unsigned long long)rep.restarts, (unsigned long long)rep.rotations,
                  (unsigned long long)rep.chain_breaks);
    qc_sb_append_json_string(&sb, rep.diagnosis);
    qc_sb_append(&sb, ",\"anomalies\":[");
    int na = 0;
    if (rep.chain_breaks > 0) {
        qc_sb_appendf(&sb, "\"%llu prev_hash break(s) detected\"", (unsigned long long)rep.chain_breaks);
        ++na;
    }
    if (rep.trailing_bytes > 0) {
        if (na) qc_sb_append(&sb, ",");
        qc_sb_appendf(&sb, "\"%zu trailing bytes \\u2014 interrupted write, file is truncated\"",
                      rep.trailing_bytes);
        ++na;
    }
    qc_sb_appendf(&sb, "],\"anomaly_count\":%llu,\"size_bytes\":%zu,\"monotonic_span_s\":null,"
                  "\"algorithm\":\"sha256-64 (truncated SHA-256 chain; order verification, not full 256-bit tamper evidence)\",\"checked_at\":",
                  (unsigned long long)rep.anomalies, rep.size_bytes);
    char iso[40];
    qc_api_iso_now(iso, sizeof(iso));
    qc_sb_append_json_string(&sb, iso);
    qc_sb_append(&sb, "}");
    qc_api_reply(res, 200, &sb);
    return 0;
}

static int h_tape(void *ctx, const qc_http_request_t *req, qc_http_response_t *res) {
    (void)req;
    qc_app_t *app = ctx;
    qc_trade_row_t trades[50];
    size_t nt = 0;
    if (app->broker_ok)
        qc_ledger_recent_trades(&app->broker.ledger, 50, trades, 50, &nt);
    qc_sb_t sb;
    qc_sb_init(&sb);
    qc_sb_append(&sb, "{\"trades\":");
    emit_trades(&sb, trades, nt);
    qc_sb_append(&sb, "}");
    qc_api_reply(res, 200, &sb);
    return 0;
}

/* ---------- Route table ---------- */

const qc_route_t qc_api_routes[] = {
    {"GET", "/api/health", h_health},
    {"GET", "/api/overview", h_overview},
    {"GET", "/api/symbols", h_symbols_list},
    {"POST", "/api/symbols", h_symbols_add},
    {"DELETE", "/api/symbols/{symbol}", h_symbols_remove},
    {"GET", "/api/trend/{symbol}", h_trend},
    {"GET", "/api/predictions/screener", h_screener},
    {"GET", "/api/predictions/{symbol}", h_predictions},
    {"GET", "/api/predictions/advanced/{symbol}", h_predictions_advanced},
    {"GET", "/api/predictions/review/{symbol}", h_predictions_review},
    {"GET", "/api/signals", h_signals},
    {"GET", "/api/performance", h_performance},
    {"GET", "/api/paper/state", h_paper_state},
    {"POST", "/api/paper/order", h_paper_order},
    {"POST", "/api/paper/reset", h_paper_reset},
    {"POST", "/api/paper/autopilot/engage", h_autopilot_engage},
    {"POST", "/api/paper/autopilot/disengage", h_autopilot_disengage},
    {"GET", "/api/paper/autopilot/status", h_autopilot_status},
    {"POST", "/api/alpaca/config", h_alpaca_config},
    {"GET", "/api/alpaca/status", h_alpaca_status},
    {"POST", "/api/alpaca/order", h_alpaca_order},
    {"GET", "/api/cio/metrics", h_cio_metrics},
    {"POST", "/api/ops/kill_switch", h_kill_switch},
    {"POST", "/api/ops/reset", h_ops_reset},
    {"POST", "/api/ops/start_surveillance", h_start_surveillance},
    {"GET", "/api/sim/ledger_verify", h_ledger_verify},
    {"GET", "/api/tape", h_tape},
    /* execution */
    {"POST", "/api/execution/simulate", h_exec_simulate},
    {"GET", "/api/nexus/telemetry", h_nexus_telemetry},
    {"POST", "/api/nexus/start", h_nexus_start},
    {"GET", "/api/nexus/logs", h_nexus_logs},
    {"POST", "/api/nexus/ghost_execute", h_ghost_execute},
    {"GET", "/api/nexus/ghost_status", h_ghost_status},
    {"GET", "/api/day_trading/analyze/{symbol}", h_day_analyze},
    {"GET", "/api/intraday/backtest/{symbol}", h_intraday_backtest},
    {"POST", "/api/day_trading/scalp", h_scalp},
    {"GET", "/api/day_trading/alerts", h_day_alerts},
    {"POST", "/api/rl/train", h_rl_train},
    /* infra */
    {"POST", "/api/hivemind/start_daemon", h_hivemind_start},
    {"GET", "/api/hivemind/status", h_hivemind_status},
    {"GET", "/api/hivemind/logs", h_hivemind_logs},
    {"GET", "/api/statarb/status", h_statarb_status},
    {"POST", "/api/time_machine/run", h_tm_run},
    {"GET", "/api/time_machine/report", h_tm_report},
    {"GET", "/api/macro/state", h_macro_state},
    {"GET", "/api/alt_data/feed", h_alt_feed},
    {"GET", "/api/vol/surface", h_vol_surface},
    {"GET", "/api/vol/chain", h_vol_chain},
    {"GET", "/api/mlops/health", h_mlops_health},
    {"POST", "/api/risk/gauntlet", h_gauntlet},
    {"POST", "/api/seed/force", h_seed_force},
    {"GET", "/api/seed/status", h_seed_status},
    /* research */
    {"GET", "/api/research/hrp", h_hrp},
    {"GET", "/api/research/validation", h_validation},
    {"POST", "/api/backtest/run", h_backtest},
    {"POST", "/api/alpha/scan", h_alpha_scan},
    {"GET", "/api/alpha/signals", h_alpha_signals},
    /* pages (Phase 8 static HTML) */
    {"GET", "/", h_page_dashboard},
    {"GET", "/dashboard", h_page_dashboard},
    {"GET", "/trends", h_page_trends},
    {"GET", "/predictions", h_page_predictions},
    {"GET", "/execution", h_page_execution},
    {"GET", "/signals", h_page_signals},
    {"GET", "/research", h_page_research},
    {"GET", "/nexus", h_page_nexus},
    {"GET", "/alpha", h_page_alpha},
    {"GET", "/backtest", h_page_backtest},
    {"GET", "/paper", h_page_paper_trading},
    {"GET", "/paper_trading", h_page_paper_trading},
    {"GET", "/statarb", h_page_statarb},
    {"GET", "/hivemind", h_page_hivemind},
    {"GET", "/sim_lab", h_page_sim_lab},
    {"GET", "/ops", h_page_ops},
    {"GET", "/alt_data", h_page_alt_data},
    {"GET", "/rl_lab", h_page_rl_lab},
    {"GET", "/cio", h_page_cio},
    {"GET", "/time_machine", h_page_time_machine},
    {"GET", "/alpha_decay", h_page_alpha_decay},
    {"GET", "/volatility", h_page_volatility},
    {"GET", "/macro", h_page_macro},
    {"GET", "/day_trading", h_page_day_trading},
};

size_t qc_api_route_count(void) {
    return sizeof(qc_api_routes) / sizeof(qc_api_routes[0]);
}
