#include "quantcore/market_data.h"
#include "quantcore/provider.h"

#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define QC_CSV_CAP 6000

void qc_price_matrix_free(qc_price_matrix_t *m) {
    if (m == NULL) return;
    free(m->dates_ns);
    free(m->prices);
    memset(m, 0, sizeof(*m));
}

static void upper_trim(char *dst, size_t cap, const char *src, size_t len) {
    while (len > 0 && isspace((unsigned char)*src)) { ++src; --len; }
    while (len > 0 && isspace((unsigned char)src[len - 1])) --len;
    size_t i = 0;
    for (; i < len && i + 1 < cap; ++i) dst[i] = (char)toupper((unsigned char)src[i]);
    dst[i] = '\0';
}

static void strip_ext(char *name) {
    char *dot = strrchr(name, '.');
    if (dot != NULL) *dot = '\0';
}

int qc_list_csv_symbols(const char *data_dir, char names[][QC_MAX_SYMBOL], int max_names) {
    if (data_dir == NULL || names == NULL || max_names <= 0) return 0;
    char dir_path[640];
    snprintf(dir_path, sizeof(dir_path), "%s/csv/equities", data_dir);
    DIR *d = opendir(dir_path);
    if (d == NULL) return 0;
    int n = 0;
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL && n < max_names) {
        const char *name = ent->d_name;
        const size_t len = strlen(name);
        if (len < 5 || strcmp(name + len - 4, ".csv") != 0) continue;
        if (len >= QC_MAX_SYMBOL) continue;
        char sym[QC_MAX_SYMBOL];
        memcpy(sym, name, len + 1);
        strip_ext(sym);
        snprintf(names[n], QC_MAX_SYMBOL, "%s", sym);
        ++n;
    }
    closedir(d);
    /* Sort alphabetically. */
    for (int i = 0; i < n; ++i) {
        for (int j = i + 1; j < n; ++j) {
            if (strcmp(names[j], names[i]) < 0) {
                char tmp[QC_MAX_SYMBOL];
                memcpy(tmp, names[i], QC_MAX_SYMBOL);
                memcpy(names[i], names[j], QC_MAX_SYMBOL);
                memcpy(names[j], tmp, QC_MAX_SYMBOL);
            }
        }
    }
    return n;
}

static void reverse_bars(qc_bar_t *bars, size_t n) {
    for (size_t i = 0; i < n / 2; ++i) {
        qc_bar_t tmp = bars[i];
        bars[i] = bars[n - 1 - i];
        bars[n - 1 - i] = tmp;
    }
}

static size_t find_ts(const qc_bar_t *bars, size_t n, int64_t ts) {
    size_t lo = 0, hi = n;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        if (bars[mid].timestamp_ns < ts) lo = mid + 1;
        else hi = mid;
    }
    if (lo < n && bars[lo].timestamp_ns == ts) return lo;
    return (size_t)-1;
}

int qc_load_aligned_closes(const char *data_dir, const char *symbols_csv, qc_price_matrix_t *out) {
    if (data_dir == NULL || symbols_csv == NULL || out == NULL) return -1;
    memset(out, 0, sizeof(*out));

    char requested[QC_ALIGN_MAX_SYMBOLS][QC_MAX_SYMBOL];
    int n_req = 0;
    char buf[512];
    const int written = snprintf(buf, sizeof(buf), "%s", symbols_csv);
    if (written < 0 || (size_t)written >= sizeof(buf)) return -1;
    char *saveptr = NULL;
    for (char *tok = strtok_r(buf, ",", &saveptr); tok != NULL && n_req < QC_ALIGN_MAX_SYMBOLS;
         tok = strtok_r(NULL, ",", &saveptr)) {
        char sym[QC_MAX_SYMBOL];
        upper_trim(sym, sizeof(sym), tok, strlen(tok));
        if (sym[0] == '\0') continue;
        int dup = 0;
        for (int k = 0; k < n_req; ++k) if (strcmp(requested[k], sym) == 0) dup = 1;
        if (!dup) snprintf(requested[n_req++], QC_MAX_SYMBOL, "%s", sym);
    }
    if (n_req == 0) return 0;

    qc_bar_t **loaded = calloc((size_t)n_req, sizeof(qc_bar_t *));
    size_t *counts = calloc((size_t)n_req, sizeof(size_t));
    if (loaded == NULL || counts == NULL) {
        free(loaded); free(counts);
        return -1;
    }
    int n_loaded = 0;
    for (int k = 0; k < n_req; ++k) {
        qc_bar_t *bars = calloc(QC_CSV_CAP, sizeof(qc_bar_t));
        if (bars == NULL) continue;
        size_t n = 0;
        if (qc_provider_load_symbol(data_dir, requested[k], bars, QC_CSV_CAP, &n) != 0 || n < 3) {
            free(bars);
            continue;
        }
        if (bars[0].timestamp_ns > bars[n - 1].timestamp_ns) reverse_bars(bars, n);
        loaded[n_loaded] = bars;
        counts[n_loaded] = n;
        memcpy(out->symbols[n_loaded], requested[k], QC_MAX_SYMBOL);
        ++n_loaded;
    }
    if (n_loaded == 0) {
        free(loaded); free(counts);
        return 0;
    }
    const size_t cap_rows = counts[0];
    int64_t *dates = malloc(cap_rows * sizeof(int64_t));
    double *prices = malloc(cap_rows * (size_t)n_loaded * sizeof(double));
    if (dates == NULL || prices == NULL) {
        free(dates); free(prices);
        for (int k = 0; k < n_loaded; ++k) free(loaded[k]);
        free(loaded); free(counts);
        return -1;
    }
    size_t rows = 0;
    for (size_t r = 0; r < counts[0]; ++r) {
        const int64_t ts = loaded[0][r].timestamp_ns;
        int ok = 1;
        double row[QC_ALIGN_MAX_SYMBOLS];
        row[0] = loaded[0][r].close;
        for (int k = 1; k < n_loaded; ++k) {
            const size_t idx = find_ts(loaded[k], counts[k], ts);
            if (idx == (size_t)-1) { ok = 0; break; }
            row[k] = loaded[k][idx].close;
        }
        if (!ok) continue;
        if (row[0] <= 0.0) continue;
        dates[rows] = ts;
        for (int k = 0; k < n_loaded; ++k) prices[rows * (size_t)n_loaded + (size_t)k] = row[k];
        ++rows;
    }
    for (int k = 0; k < n_loaded; ++k) free(loaded[k]);
    free(loaded); free(counts);
    if (rows == 0) {
        free(dates); free(prices);
        return 0;
    }
    out->n_symbols = (size_t)n_loaded;
    out->n_days = rows;
    out->dates_ns = dates;
    out->prices = prices;
    return 0;
}
