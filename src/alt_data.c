#include "quantcore/alt_data.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static const char *const POS_WORDS[] = {
    "beat", "beats", "upgrade", "upgrades", "rally", "rallies", "surge", "surges",
    "jump", "jumps", "gain", "gains", "strong", "bullish", "soar", "soars",
    "record", "outperform", "growth", "profit", "profits", "rise", "rises", "boom",
    "optimism", "recovery", "breakout", "approval", "upbeat", "exceed", "exceeds",
    "win", "wins", "boost", "boosts", "higher", "advance", "advances", "buy",
    "upside", "positive", "resilient", "expansion", "good", "lifts", "raises", NULL,
};
static const char *const NEG_WORDS[] = {
    "miss", "misses", "downgrade", "downgrades", "plunge", "plunges", "crash",
    "crashes", "drop", "drops", "fall", "falls", "weak", "bearish", "sink", "sinks",
    "loss", "losses", "recession", "fear", "fears", "decline", "declines", "slump",
    "selloff", "warning", "cut", "cuts", "layoff", "layoffs", "default", "bankruptcy",
    "probe", "lawsuit", "lower", "tumble", "tumbles", "dive", "dives", "risk",
    "risks", "downside", "negative", "sell", "crisis", "turmoil", "bad", "fraud",
    "investigation", NULL,
};

static int in_list(const char *const *list, const char *word) {
    for (size_t i = 0; list[i] != NULL; ++i) {
        if (strcmp(list[i], word) == 0) return 1;
    }
    return 0;
}

static int tokenize(const char *text, int *out_pos, int *out_neg, int *out_neu) {
    int n = 0, pos = 0, neg = 0, neu = 0;
    int negate_next = 0;
    const char *p = text != NULL ? text : "";
    while (*p) {
        while (*p && !isalpha((unsigned char)*p) && *p != '\'') ++p;
        if (!*p) break;
        char w[32];
        size_t len = 0;
        while (*p && (isalpha((unsigned char)*p) || *p == '\'')) {
            if (len + 1 < sizeof(w)) w[len++] = (char)tolower((unsigned char)*p);
            ++p;
        }
        w[len] = '\0';
        if (len == 0) continue;
        ++n;
        int is_negation = (strcmp(w, "not") == 0 || strcmp(w, "no") == 0 ||
                           strcmp(w, "never") == 0 || strcmp(w, "without") == 0 ||
                           strcmp(w, "dont") == 0 || strcmp(w, "doesnt") == 0);
        if (is_negation) {
            negate_next = 1;
            ++neu;
            continue;
        }
        int polarity = 0;
        if (in_list(POS_WORDS, w)) polarity = 1;
        else if (in_list(NEG_WORDS, w)) polarity = -1;
        if (polarity != 0) {
            if (negate_next) polarity = -polarity;
            if (polarity > 0) ++pos;
            else ++neg;
            negate_next = 0;
        } else {
            ++neu;
        }
    }
    *out_pos = pos;
    *out_neg = neg;
    *out_neu = neu;
    return n;
}

static double raw_score(const char *text, int *n_words, int *pos, int *neg, int *neu) {
    int p = 0, n = 0, u = 0;
    const int words = tokenize(text, &p, &n, &u);
    if (n_words) *n_words = words;
    if (pos) *pos = p;
    if (neg) *neg = n;
    if (neu) *neu = u;
    const double sum = (double)p - (double)n;
    const double compound = sum / sqrt(sum * sum + 15.0);
    if (compound > 1.0) return 1.0;
    if (compound < -1.0) return -1.0;
    return compound;
}

double qc_sentiment_score(const char *text) {
    return raw_score(text, NULL, NULL, NULL, NULL);
}

double qc_sentiment_confidence(const char *text, double compound) {
    int words = 0, p = 0, n = 0, u = 0;
    raw_score(text, &words, &p, &n, &u);
    const double neu = words > 0 ? (double)u / (double)words : 1.0;
    double conf = 0.50 + 0.35 * fabs(compound) + 0.15 * (1.0 - neu) +
                  fmin(0.10, (double)(words > 1 ? words : 1) / 100.0);
    if (conf < 0.50) conf = 0.50;
    if (conf > 0.99) conf = 0.99;
    return conf;
}

static double round3(double x) { return isfinite(x) ? rint(x * 1000.0) / 1000.0 : x; }

static void mkdir_parents(const char *path) {
    if (path == NULL) return;
    char buf[512];
    snprintf(buf, sizeof(buf), "%.511s", path);
    char *slash = strrchr(buf, '/');
    if (slash == NULL) return;
    *slash = '\0';
    for (char *p = buf + 1; *p; ++p) {
        if (*p == '/') {
            *p = '\0';
            mkdir(buf, 0755);
            *p = '/';
        }
    }
    mkdir(buf, 0755);
}

static char *read_file(const char *path, size_t *len_out) {
    FILE *f = fopen(path, "rb");
    if (f == NULL) return NULL;
    fseek(f, 0, SEEK_END);
    const long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz < 0 || sz > 4 * 1024 * 1024) {
        fclose(f);
        return NULL;
    }
    char *buf = malloc((size_t)sz + 1);
    if (buf == NULL) {
        fclose(f);
        return NULL;
    }
    const size_t rd = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    buf[rd] = '\0';
    if (len_out) *len_out = rd;
    return buf;
}

/* Keeps the first max_items top-level elements of a JSON array string. */
static void trim_json_array(char *json, int max_items) {
    if (json == NULL) return;
    char *start = json;
    while (*start && isspace((unsigned char)*start)) ++start;
    if (*start != '[') return;
    char *end = json + strlen(json);
    while (end > start && isspace((unsigned char)end[-1])) --end;
    if (end <= start + 1 || end[-1] != ']') return;
    const char *p = start + 1;
    int depth = 0, in_str = 0, items = 0;
    while (p < end - 1) {
        const char c = *p;
        if (in_str) {
            if (c == '\\' && p + 1 < end - 1) ++p;
            else if (c == '"') in_str = 0;
        } else if (c == '"') {
            in_str = 1;
        } else if (c == '{' || c == '[') {
            ++depth;
        } else if (c == '}' || c == ']') {
            if (depth > 0) --depth;
        } else if (c == ',' && depth == 0) {
            ++items;
            if (items == max_items) {
                char *cut = (char *)p;
                cut[0] = ']';
                cut[1] = '\0';
                return;
            }
        }
        ++p;
    }
}

int qc_satellite_ingest(const char *data_dir, const char *headline, const char *source,
                        qc_sb_t *out) {
    if (data_dir == NULL || headline == NULL || headline[0] == '\0') return -1;
    const double score = round3(qc_sentiment_score(headline));
    const double conf = round3(qc_sentiment_confidence(headline, qc_sentiment_score(headline)));
    const time_t now = time(NULL);
    struct tm tm;
    gmtime_r(&now, &tm);
    char ts[32];
    strftime(ts, sizeof(ts), "%Y-%m-%dT%H:%M:%S", &tm);
    qc_sb_t item;
    qc_sb_init(&item);
    qc_sb_append(&item, "{\"type\":\"NEWS_SENTIMENT\",\"timestamp\":");
    qc_sb_append_json_string(&item, ts);
    qc_sb_append(&item, ",\"headline\":");
    qc_sb_append_json_string(&item, headline);
    qc_sb_append(&item, ",\"source\":");
    qc_sb_append_json_string(&item, source != NULL ? source : "Manual");
    qc_sb_append(&item, ",\"sentiment_score\":");
    qc_sb_append_json_number(&item, score);
    qc_sb_append(&item, ",\"confidence\":");
    qc_sb_append_json_number(&item, conf);
    qc_sb_append(&item, ",\"entities\":[\"MACRO\",\"LIVE\"]}");
    if (out != NULL) qc_sb_append(out, qc_sb_cstr(&item));

    char path[640];
    snprintf(path, sizeof(path), "%s/satellite_feed.json", data_dir);
    char *existing = read_file(path, NULL);
    qc_sb_t combined;
    qc_sb_init(&combined);
    qc_sb_append(&combined, "[");
    qc_sb_append(&combined, qc_sb_cstr(&item));
    int appended = 1;
    if (existing != NULL) {
        const char *s = existing;
        while (*s && isspace((unsigned char)*s)) ++s;
        size_t len = strlen(s);
        while (len > 0 && isspace((unsigned char)s[len - 1])) --len;
        if (len >= 2 && s[0] == '[' && s[len - 1] == ']') {
            /* inner: s[1..len-2] */
            const char *inner = s + 1;
            size_t ilen = len - 2;
            while (ilen > 0 && isspace((unsigned char)*inner)) { ++inner; --ilen; }
            while (ilen > 0 && isspace((unsigned char)inner[ilen - 1])) --ilen;
            if (ilen > 0) {
                /* Skip duplicates by exact headline field. */
                qc_sb_t pat_sb;
                qc_sb_init(&pat_sb);
                qc_sb_append(&pat_sb, "\"headline\":");
                qc_sb_append_json_string(&pat_sb, headline);
                char *inner_copy = malloc(ilen + 1);
                int duplicate = 0;
                if (inner_copy != NULL) {
                    memcpy(inner_copy, inner, ilen);
                    inner_copy[ilen] = '\0';
                    duplicate = strstr(inner_copy, qc_sb_cstr(&pat_sb)) != NULL;
                    free(inner_copy);
                }
                qc_sb_free(&pat_sb);
                if (!duplicate) {
                    qc_sb_append(&combined, ",");
                    qc_sb_append_n(&combined, inner, ilen);
                } else {
                    appended = 0;
                }
            }
        }
    }
    qc_sb_append(&combined, "]");
    if (!appended) {
        /* Duplicate headline: keep the existing array unchanged. */
        qc_sb_clear(&combined);
        if (existing != NULL) {
            const char *s = existing;
            while (*s && isspace((unsigned char)*s)) ++s;
            qc_sb_append(&combined, s);
        } else {
            qc_sb_append(&combined, "[]");
        }
    }
    trim_json_array(combined.buf, 50);
    mkdir_parents(path);
    char tmp[700];
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    FILE *f = fopen(tmp, "wb");
    int rc = -1;
    if (f != NULL) {
        fwrite(qc_sb_cstr(&combined), 1, strlen(qc_sb_cstr(&combined)), f);
        fflush(f);
        fsync(fileno(f));
        fclose(f);
        if (rename(tmp, path) == 0) rc = 0;
        else remove(tmp);
    }
    free(existing);
    qc_sb_free(&item);
    qc_sb_free(&combined);
    return rc;
}

int qc_satellite_feed_json(const char *data_dir, qc_sb_t *out) {
    if (data_dir == NULL || out == NULL) return -1;
    char path[640];
    snprintf(path, sizeof(path), "%s/satellite_feed.json", data_dir);
    char *raw = read_file(path, NULL);
    if (raw == NULL) {
        qc_sb_append(out, "[]");
        return 0;
    }
    const char *s = raw;
    while (*s && isspace((unsigned char)*s)) ++s;
    size_t len = strlen(s);
    while (len > 0 && isspace((unsigned char)s[len - 1])) --len;
    if (len >= 2 && s[0] == '[' && s[len - 1] == ']') {
        char *trimmed = malloc(len + 1);
        if (trimmed != NULL) {
            memcpy(trimmed, s, len);
            trimmed[len] = '\0';
            trim_json_array(trimmed, 50);
            qc_sb_append(out, trimmed);
            free(trimmed);
            free(raw);
            return 0;
        }
    }
    qc_sb_append(out, "[]");
    free(raw);
    return 0;
}
