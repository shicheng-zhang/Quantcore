#include "quantcore/json.h"

#include <ctype.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int sb_reserve(qc_sb_t *sb, size_t extra) {
    if (sb->len + extra + 1 <= sb->cap) return 0;
    size_t cap = sb->cap ? sb->cap : 128;
    while (cap < sb->len + extra + 1) cap *= 2;
    char *p = realloc(sb->buf, cap);
    if (p == NULL) return -1;
    sb->buf = p;
    sb->cap = cap;
    return 0;
}

void qc_sb_init(qc_sb_t *sb) {
    if (sb == NULL) return;
    sb->buf = NULL;
    sb->len = 0;
    sb->cap = 0;
}

void qc_sb_free(qc_sb_t *sb) {
    if (sb == NULL) return;
    free(sb->buf);
    sb->buf = NULL;
    sb->len = 0;
    sb->cap = 0;
}

void qc_sb_clear(qc_sb_t *sb) {
    if (sb == NULL) return;
    sb->len = 0;
    if (sb->buf != NULL) sb->buf[0] = '\0';
}

int qc_sb_append_n(qc_sb_t *sb, const char *s, size_t n) {
    if (sb == NULL || s == NULL) return -1;
    if (sb_reserve(sb, n) != 0) return -1;
    memcpy(sb->buf + sb->len, s, n);
    sb->len += n;
    sb->buf[sb->len] = '\0';
    return 0;
}

int qc_sb_append(qc_sb_t *sb, const char *s) {
    if (s == NULL) s = "";
    return qc_sb_append_n(sb, s, strlen(s));
}

int qc_sb_appendf(qc_sb_t *sb, const char *fmt, ...) {
    if (sb == NULL || fmt == NULL) return -1;
    char tmp[512];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    if (n < 0) return -1;
    if ((size_t)n < sizeof(tmp)) return qc_sb_append_n(sb, tmp, (size_t)n);
    char *big = malloc((size_t)n + 1);
    if (big == NULL) return -1;
    va_start(ap, fmt);
    vsnprintf(big, (size_t)n + 1, fmt, ap);
    va_end(ap);
    const int rc = qc_sb_append_n(sb, big, (size_t)n);
    free(big);
    return rc;
}

int qc_sb_append_json_string(qc_sb_t *sb, const char *s) {
    if (sb == NULL) return -1;
    if (s == NULL) return qc_sb_append(sb, "null");
    if (qc_sb_append_n(sb, "\"", 1) != 0) return -1;
    for (const unsigned char *p = (const unsigned char *)s; *p; ++p) {
        const unsigned char c = *p;
        if (c == '"') {
            if (qc_sb_append(sb, "\\\"") != 0) return -1;
        } else if (c == '\\') {
            if (qc_sb_append(sb, "\\\\") != 0) return -1;
        } else if (c == '\n') {
            if (qc_sb_append(sb, "\\n") != 0) return -1;
        } else if (c == '\r') {
            if (qc_sb_append(sb, "\\r") != 0) return -1;
        } else if (c == '\t') {
            if (qc_sb_append(sb, "\\t") != 0) return -1;
        } else if (c < 0x20) {
            if (qc_sb_appendf(sb, "\\u%04x", (unsigned)c) != 0) return -1;
        } else {
            if (qc_sb_append_n(sb, (const char *)p, 1) != 0) return -1;
        }
    }
    return qc_sb_append_n(sb, "\"", 1);
}

int qc_sb_append_json_number(qc_sb_t *sb, double x) {
    if (!isfinite(x)) return qc_sb_append(sb, "null");
    if (x == 0.0) return qc_sb_append(sb, "0.0");
    char buf[64];
    snprintf(buf, sizeof(buf), "%.15g", x);
    /* Keep floats distinguishable from ints is not required by JSON. */
    return qc_sb_append(sb, buf);
}

const char *qc_sb_cstr(const qc_sb_t *sb) {
    if (sb == NULL || sb->buf == NULL) return "";
    return sb->buf;
}

/* --- Flat JSON getters --- */

static const char *skip_ws(const char *p) {
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') ++p;
    return p;
}

/* Finds the value start for a top-level-style "key":. Respects strings and
 * nested braces/brackets only to skip over earlier strings safely. */
static const char *find_value(const char *json, const char *key) {
    if (json == NULL || key == NULL) return NULL;
    const size_t klen = strlen(key);
    const char *p = json;
    while ((p = strchr(p, '"')) != NULL) {
        const char *start = p + 1;
        const char *end = start;
        while (*end && *end != '"') {
            if (*end == '\\' && end[1]) end += 2;
            else ++end;
        }
        if (*end != '"') return NULL;
        const size_t slen = (size_t)(end - start);
        const char *after = skip_ws(end + 1);
        if (slen == klen && strncmp(start, key, klen) == 0 && *after == ':') {
            return skip_ws(after + 1);
        }
        p = end + 1;
    }
    return NULL;
}

static int parse_json_string(const char *p, char *out, size_t cap) {
    if (*p != '"') return 0;
    ++p;
    size_t i = 0;
    while (*p && *p != '"') {
        char c = *p++;
        if (c == '\\' && *p) {
            const char esc = *p++;
            switch (esc) {
                case 'n': c = '\n'; break;
                case 't': c = '\t'; break;
                case 'r': c = '\r'; break;
                case 'b': c = '\b'; break;
                case 'f': c = '\f'; break;
                case '"': c = '"'; break;
                case '\\': c = '\\'; break;
                case '/': c = '/'; break;
                case 'u': {
                    /* Keep it simple: skip 4 hex digits, emit '?'. */
                    for (int k = 0; k < 4 && isxdigit((unsigned char)p[k]); ++k) ++p;
                    c = '?';
                    break;
                }
                default: c = esc; break;
            }
        }
        if (out != NULL && cap > 0) {
            if (i + 1 < cap) out[i] = c;
        }
        ++i;
    }
    if (*p != '"') return 0;
    if (out != NULL && cap > 0) out[i < cap ? i : cap - 1] = '\0';
    return 1;
}

int qc_json_get_string(const char *json, const char *key, char *out, size_t cap) {
    const char *v = find_value(json, key);
    if (v == NULL || *v != '"') return 0;
    return parse_json_string(v, out, cap);
}

int qc_json_get_double(const char *json, const char *key, double *out) {
    const char *v = find_value(json, key);
    if (v == NULL) return 0;
    if (strncmp(v, "null", 4) == 0) return 0;
    char *end = NULL;
    const double x = strtod(v, &end);
    if (end == v) return 0;
    if (out != NULL) *out = x;
    return 1;
}

int qc_json_get_int(const char *json, const char *key, long *out) {
    const char *v = find_value(json, key);
    if (v == NULL) return 0;
    if (strncmp(v, "null", 4) == 0) return 0;
    char *end = NULL;
    const long x = strtol(v, &end, 10);
    if (end == v) return 0;
    if (out != NULL) *out = x;
    return 1;
}

int qc_json_get_bool(const char *json, const char *key, int *out) {
    const char *v = find_value(json, key);
    if (v == NULL) return 0;
    if (strncmp(v, "true", 4) == 0) {
        if (out != NULL) *out = 1;
        return 1;
    }
    if (strncmp(v, "false", 5) == 0) {
        if (out != NULL) *out = 0;
        return 1;
    }
    return 0;
}

int qc_json_get_string_array(const char *json, const char *key, char *items,
                             size_t item_stride, size_t max_items) {
    const char *v = find_value(json, key);
    if (v == NULL || *v != '[') return 0;
    ++v;
    size_t count = 0;
    v = skip_ws(v);
    while (*v && *v != ']' && count < max_items) {
        if (*v == '"') {
            if (items != NULL) parse_json_string(v, items + count * item_stride, item_stride);
            ++count;
            v = skip_ws(v + 1);
            int in_str = 1;
            while (*v && in_str) {
                if (*v == '\\' && v[1]) v += 2;
                else if (*v == '"') { ++v; in_str = 0; }
                else ++v;
            }
        } else {
            while (*v && *v != ',' && *v != ']') ++v;
        }
        v = skip_ws(v);
        if (*v == ',') v = skip_ws(v + 1);
    }
    return (int)count;
}
