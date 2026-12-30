#include "quantcore/provider.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef QC_HAVE_CURL
#include <curl/curl.h>
#endif

static char g_last_error[256] = "";

const char *qc_provider_last_error(void) { return g_last_error; }

static void set_error(const char *msg) { snprintf(g_last_error, sizeof(g_last_error), "%s", msg); }

static int parse_date(const char *s, int64_t *ts_ns) {
    int y = 0, mo = 0, d = 0, h = 0, mi = 0, se = 0;
    const int n = sscanf(s, "%d-%d-%d %d:%d:%d", &y, &mo, &d, &h, &mi, &se);
    if (n < 3) return -1;
    if (n < 4) h = 0;
    if (n < 5) mi = 0;
    if (n < 6) se = 0;
    struct tm tm;
    memset(&tm, 0, sizeof(tm));
    tm.tm_year = y - 1900;
    tm.tm_mon = mo - 1;
    tm.tm_mday = d;
    tm.tm_hour = h;
    tm.tm_min = mi;
    tm.tm_sec = se;
    const time_t t = timegm(&tm);
    if (t < 0) return -1;
    *ts_ns = (int64_t)t * 1000000000LL;
    return 0;
}

static int parse_line(char *line, qc_bar_t *bar) {
    char *fields[8];
    int nf = 0;
    char *p = line;
    fields[nf++] = p;
    while (*p && nf < 8) {
        if (*p == ',') {
            *p = '\0';
            fields[nf++] = p + 1;
        }
        ++p;
    }
    if (nf < 6) return 0;
    int64_t ts = 0;
    if (parse_date(fields[0], &ts) != 0) return 0;
    double vals[5];
    for (int k = 0; k < 5; ++k) {
        char *end = NULL;
        vals[k] = strtod(fields[k + 1], &end);
        if (end == fields[k + 1] || !isfinite(vals[k])) return 0;
    }
    const double o = vals[0], h = vals[1], l = vals[2], c = vals[3], v = vals[4];
    memset(bar, 0, sizeof(*bar));
    bar->timestamp_ns = ts;
    bar->open = o;
    bar->high = h;
    bar->low = l;
    bar->close = c;
    bar->volume = v;
    return 1;
}

int qc_provider_parse_csv_string(const char *csv, qc_bar_t *out, size_t cap, size_t *n_out) {
    if (csv == NULL || out == NULL || n_out == NULL) return -1;
    if (cap == 0) {
        *n_out = 0;
        return 0;
    }
    /* Keep the most recent `cap` valid rows: when the file has more rows than
     * the buffer, the oldest rows are overwritten in a ring, then rotated back
     * into ascending time order. */
    size_t total = 0;
    const char *p = csv;
    char line[512];
    while (*p) {
        const char *nl = strchr(p, '\n');
        const size_t len = nl != NULL ? (size_t)(nl - p) : strlen(p);
        if (len < sizeof(line)) {
            memcpy(line, p, len);
            line[len] = '\0';
            char *end = line + len;
            while (end > line && (end[-1] == '\r' || end[-1] == ' ')) *--end = '\0';
            if (end > line) {
                /* Skip header or comment lines. */
                if (!(isalpha((unsigned char)line[0]) && strchr(line, '-') == NULL)) {
                    qc_bar_t bar;
                    if (parse_line(line, &bar)) {
                        out[total % cap] = bar;
                        ++total;
                    }
                }
            }
        }
        if (nl == NULL) break;
        p = nl + 1;
    }
    if (total <= cap) {
        *n_out = total;
        return 0;
    }
    /* Rotate [oldest..newest] from ring layout back to ascending order:
     * sequence out[total % cap .. cap-1], out[0 .. total % cap - 1]. */
    const size_t start = total % cap;
    for (size_t i = 0; i < cap / 2; ++i) {
        qc_bar_t tmp = out[i];
        out[i] = out[cap - 1 - i];
        out[cap - 1 - i] = tmp;
    }
    for (size_t i = 0; i < (cap - start) / 2; ++i) {
        qc_bar_t tmp = out[i];
        out[i] = out[cap - start - 1 - i];
        out[cap - start - 1 - i] = tmp;
    }
    for (size_t i = 0; i < start / 2; ++i) {
        const size_t a = cap - start + i;
        const size_t b = cap - 1 - i;
        qc_bar_t tmp = out[a];
        out[a] = out[b];
        out[b] = tmp;
    }
    *n_out = cap;
    return 0;
}

int qc_provider_load_csv(const char *path, qc_bar_t *out, size_t cap, size_t *n_out) {
    if (path == NULL || out == NULL || n_out == NULL) return -1;
    *n_out = 0;
    FILE *f = fopen(path, "rb");
    if (f == NULL) {
        set_error("cannot open CSV file");
        return -1;
    }
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return -1;
    }
    const long sz = ftell(f);
    if (sz < 0 || sz > 200L * 1024L * 1024L) {
        fclose(f);
        set_error("CSV file too large or unreadable");
        return -1;
    }
    rewind(f);
    char *buf = malloc((size_t)sz + 1);
    if (buf == NULL) {
        fclose(f);
        return -1;
    }
    const size_t rd = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    buf[rd] = '\0';
    const int rc = qc_provider_parse_csv_string(buf, out, cap, n_out);
    free(buf);
    return rc;
}

int qc_provider_load_symbol(const char *data_dir, const char *symbol, qc_bar_t *out, size_t cap,
                            size_t *n_out) {
    if (data_dir == NULL || symbol == NULL || out == NULL || n_out == NULL) return -1;
    char sym[QC_MAX_SYMBOL];
    snprintf(sym, sizeof(sym), "%s", symbol);
    for (char *p = sym; *p; ++p) {
        if (*p >= 'a' && *p <= 'z') *p = (char)(*p - 'a' + 'A');
    }
    char path[640];
    snprintf(path, sizeof(path), "%s/csv/equities/%s.csv", data_dir, sym);
    return qc_provider_load_csv(path, out, cap, n_out);
}

const char *qc_provider_stooq_symbol(const char *symbol, char *out, size_t cap) {
    if (symbol == NULL || out == NULL || cap < 2) return NULL;
    char sym[QC_MAX_SYMBOL];
    size_t len = strlen(symbol);
    if (len == 0 || len >= sizeof(sym)) return NULL;
    size_t k = 0;
    for (const char *p = symbol; *p && k + 1 < sizeof(sym); ++p) {
        const unsigned char c = (unsigned char)*p;
        if (c == ' ' || c == '\t') continue;
        sym[k++] = (char)toupper(c);
    }
    sym[k] = '\0';
    static const struct {
        const char *sym;
        const char *stooq;
    } crypto[] = {
        {"BTC-USD", "btcusd"}, {"ETH-USD", "ethusd"}, {"SOL-USD", "solusd"},
        {"AVAX-USD", "avaxusd"}, {"XRP-USD", "xrpusd"}, {"ADA-USD", "adausd"},
        {"DOGE-USD", "dogeusd"}, {"DOT-USD", "dotusd"}, {"LINK-USD", "linkusd"},
        {"BNB-USD", "bnbusd"},
    };
    for (size_t i = 0; i < sizeof(crypto) / sizeof(crypto[0]); ++i) {
        if (strcmp(sym, crypto[i].sym) == 0) {
            snprintf(out, cap, "%s", crypto[i].stooq);
            return out;
        }
    }
    int alpha = 1;
    for (const char *p = sym; *p; ++p)
        if (!isalpha((unsigned char)*p)) alpha = 0;
    if (alpha && k <= 5) {
        snprintf(out, cap, "%s.us", sym);
        for (char *p = out; *p; ++p) *p = (char)tolower((unsigned char)*p);
        return out;
    }
    return NULL;
}

#ifdef QC_HAVE_CURL

typedef struct {
    char *data;
    size_t size;
    size_t cap;
} curl_buf_t;

static size_t curl_write_cb(void *ptr, size_t size, size_t nmemb, void *userdata) {
    curl_buf_t *b = (curl_buf_t *)userdata;
    const size_t n = size * nmemb;
    if (b->size + n + 1 > b->cap) {
        const size_t new_cap = (b->size + n + 1) * 2;
        char *nb = realloc(b->data, new_cap);
        if (nb == NULL) return 0;
        b->data = nb;
        b->cap = new_cap;
    }
    memcpy(b->data + b->size, ptr, n);
    b->size += n;
    b->data[b->size] = '\0';
    return n;
}

static int period_days(const char *period) {
    if (period == NULL) return 365;
    if (strcmp(period, "1d") == 0) return 1;
    if (strcmp(period, "5d") == 0) return 5;
    if (strcmp(period, "7d") == 0) return 7;
    if (strcmp(period, "1mo") == 0) return 30;
    if (strcmp(period, "2mo") == 0) return 60;
    if (strcmp(period, "3mo") == 0) return 90;
    if (strcmp(period, "6mo") == 0) return 180;
    if (strcmp(period, "1y") == 0) return 365;
    if (strcmp(period, "2y") == 0) return 730;
    if (strcmp(period, "5y") == 0) return 1825;
    if (strcmp(period, "10y") == 0) return 3650;
    return -1; /* ytd / max: no date bounds */
}

int qc_provider_fetch_ohlcv(const char *symbol, const char *period, const char *interval,
                            qc_bar_t *out, size_t cap, size_t *n_out) {
    if (symbol == NULL || out == NULL || n_out == NULL) return -1;
    *n_out = 0;
    if (interval != NULL && strcmp(interval, "1d") != 0 && strcmp(interval, "1wk") != 0 &&
        strcmp(interval, "1mo") != 0) {
        set_error("Stooq is daily-only");
        return -1;
    }
    char stooq[32];
    if (qc_provider_stooq_symbol(symbol, stooq, sizeof(stooq)) == NULL) {
        set_error("unsupported symbol for Stooq");
        return -1;
    }
    char url[512];
    const int days = period_days(period);
    if (days > 0) {
        const time_t now = time(NULL);
        const time_t from = now - (time_t)(days + 10) * 86400;
        struct tm tm_from, tm_now;
        gmtime_r(&from, &tm_from);
        gmtime_r(&now, &tm_now);
        char d1[16], d2[16];
        strftime(d1, sizeof(d1), "%Y%m%d", &tm_from);
        strftime(d2, sizeof(d2), "%Y%m%d", &tm_now);
        snprintf(url, sizeof(url), "https://stooq.com/q/d/l/?s=%s&i=d&d1=%s&d2=%s", stooq, d1, d2);
    } else {
        snprintf(url, sizeof(url), "https://stooq.com/q/d/l/?s=%s&i=d", stooq);
    }
    CURL *curl = curl_easy_init();
    if (curl == NULL) {
        set_error("curl init failed");
        return -1;
    }
    curl_buf_t buf = {NULL, 0, 0};
    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, curl_write_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &buf);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 10L);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "QuantCore/1.0");
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    const CURLcode res = curl_easy_perform(curl);
    long code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &code);
    curl_easy_cleanup(curl);
    if (res != CURLE_OK || code != 200 || buf.data == NULL || buf.size == 0) {
        set_error("Stooq fetch failed");
        free(buf.data);
        return -1;
    }
    const int rc = qc_provider_parse_csv_string(buf.data, out, cap, n_out);
    free(buf.data);
    if (rc == 0 && *n_out == 0) {
        set_error("Stooq returned no rows");
        return -1;
    }
    return rc;
}

#else

int qc_provider_fetch_ohlcv(const char *symbol, const char *period, const char *interval,
                            qc_bar_t *out, size_t cap, size_t *n_out) {
    (void)symbol;
    (void)period;
    (void)interval;
    (void)out;
    (void)cap;
    if (n_out != NULL) *n_out = 0;
    set_error("provider fetch not built: libcurl headers missing (apt-get install libcurl4-openssl-dev)");
    return -1;
}

#endif
