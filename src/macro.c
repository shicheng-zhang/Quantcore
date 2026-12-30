#include "quantcore/macro.h"
#include "quantcore/json.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static void mkdir_parents(const char *path) {
    if (path == NULL) return;
    char buf[1024];
    const int written = snprintf(buf, sizeof(buf), "%s", path);
    if (written < 0 || (size_t)written >= sizeof(buf)) return;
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

void qc_macro_classify(double vix, double us10y, double dxy, const char **regime,
                       const char **color, const char **rotation) {
    if (vix > 25.0 || us10y > 5.0) {
        if (regime) *regime = "RISK-OFF";
        if (color) *color = "red";
        if (rotation) *rotation = "Defensive rotation: cash and gold";
    } else if (us10y < 3.5 && dxy < 102.0) {
        if (regime) *regime = "STAGFLATION";
        if (color) *color = "yellow";
        if (rotation) *rotation = "Rotate to commodities";
    } else {
        if (regime) *regime = "RISK-ON";
        if (color) *color = "green";
        if (rotation) *rotation = "No defensive rotation";
    }
}

int qc_macro_parse_fred_csv(const char *csv, double *value, char *date, size_t date_cap) {
    if (csv == NULL || value == NULL) return -1;
    int found = 0;
    double last_value = 0.0;
    char last_date[32] = "";
    const char *p = csv;
    int first_line = 1;
    while (*p) {
        const char *nl = strchr(p, '\n');
        const size_t len = nl != NULL ? (size_t)(nl - p) : strlen(p);
        char line[512];
        if (len < sizeof(line)) {
            memcpy(line, p, len);
            line[len] = '\0';
            char *end = line + strlen(line);
            while (end > line && (end[-1] == '\r' || end[-1] == ' ')) *--end = '\0';
            if (first_line) {
                first_line = 0;
            } else if (line[0] != '\0') {
                char *comma = strchr(line, ',');
                if (comma != NULL) {
                    *comma = '\0';
                    char *date_s = line;
                    char *val_s = comma + 1;
                    while (*val_s == ' ' || *val_s == '"') ++val_s;
                    size_t vlen = strlen(val_s);
                    while (vlen > 0 && (val_s[vlen - 1] == ' ' || val_s[vlen - 1] == '"' ||
                                         val_s[vlen - 1] == '\r'))
                        val_s[--vlen] = '\0';
                    if (*date_s != '\0' && *val_s != '\0' && strcmp(val_s, ".") != 0 &&
                        strcmp(val_s, "NA") != 0 && strcmp(val_s, "NaN") != 0) {
                        char *endp = NULL;
                        const double v = strtod(val_s, &endp);
                        if (endp != val_s && isfinite(v)) {
                            last_value = v;
                            snprintf(last_date, sizeof(last_date), "%.31s", date_s);
                            found = 1;
                        }
                    }
                }
            }
        }
        if (nl == NULL) break;
        p = nl + 1;
    }
    if (!found) return -1;
    *value = last_value;
    if (date != NULL && date_cap > 0) snprintf(date, date_cap, "%s", last_date);
    return 0;
}

int qc_macro_save_cache(const char *data_dir, int64_t fetched_at, const qc_macro_series_t *series) {
    if (data_dir == NULL || series == NULL) return -1;
    char path[640];
    snprintf(path, sizeof(path), "%s/macro_fred.json", data_dir);
    mkdir_parents(path);
    qc_sb_t sb;
    qc_sb_init(&sb);
    qc_sb_appendf(&sb, "{\"fetched_at\": %lld, \"series\": {", (long long)fetched_at);
    qc_sb_appendf(&sb, "\"vix\": {\"value\": %.6f, \"date\": ", series->vix);
    qc_sb_append_json_string(&sb, series->vix_date);
    qc_sb_appendf(&sb, "}, \"us10y\": {\"value\": %.6f, \"date\": ", series->us10y);
    qc_sb_append_json_string(&sb, series->us10y_date);
    qc_sb_appendf(&sb, "}, \"dxy\": {\"value\": %.6f, \"date\": ", series->dxy);
    qc_sb_append_json_string(&sb, series->dxy_date);
    qc_sb_append(&sb, "}}}");
    char tmp[700];
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    FILE *f = fopen(tmp, "wb");
    if (f == NULL) {
        qc_sb_free(&sb);
        return -1;
    }
    fwrite(qc_sb_cstr(&sb), 1, sb.len, f);
    fflush(f);
    fsync(fileno(f));
    fclose(f);
    qc_sb_free(&sb);
    if (rename(tmp, path) != 0) {
        remove(tmp);
        return -1;
    }
    return 0;
}

static int cache_entry(const char *json, const char *key, double *value, char *date, size_t cap) {
    char pat[32];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *p = strstr(json, pat);
    if (p == NULL) return 0;
    if (!qc_json_get_double(p, "value", value)) return 0;
    char d[32] = "";
    if (qc_json_get_string(p, "date", d, sizeof(d))) snprintf(date, cap, "%s", d);
    else if (cap > 0) date[0] = '\0';
    return 1;
}

int qc_macro_load_cache(const char *data_dir, int64_t *fetched_at, qc_macro_series_t *series) {
    if (data_dir == NULL || series == NULL) return 0;
    memset(series, 0, sizeof(*series));
    char path[640];
    snprintf(path, sizeof(path), "%s/macro_fred.json", data_dir);
    FILE *f = fopen(path, "rb");
    if (f == NULL) return 0;
    fseek(f, 0, SEEK_END);
    const long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz <= 0 || sz > 65536) {
        fclose(f);
        return 0;
    }
    char *json = calloc((size_t)sz + 1, 1);
    if (json == NULL) {
        fclose(f);
        return 0;
    }
    const size_t rd = fread(json, 1, (size_t)sz, f);
    fclose(f);
    json[rd] = '\0';
    double fa = 0.0;
    const int has_fa = qc_json_get_double(json, "fetched_at", &fa);
    double vix = 0, us10y = 0, dxy = 0;
    char dv[16], du[16], dd[16];
    const int has_vix = cache_entry(json, "vix", &vix, dv, sizeof(dv));
    const int has_u = cache_entry(json, "us10y", &us10y, du, sizeof(du));
    const int has_d = cache_entry(json, "dxy", &dxy, dd, sizeof(dd));
    free(json);
    if (!has_fa || !has_vix || !has_u || !has_d) return 0;
    if (!isfinite(vix) || !isfinite(us10y) || !isfinite(dxy)) return 0;
    if (fetched_at) *fetched_at = (int64_t)fa;
    series->has_vix = series->has_us10y = series->has_dxy = 1;
    series->vix = vix;
    series->us10y = us10y;
    series->dxy = dxy;
    snprintf(series->vix_date, sizeof(series->vix_date), "%s", dv);
    snprintf(series->us10y_date, sizeof(series->us10y_date), "%s", du);
    snprintf(series->dxy_date, sizeof(series->dxy_date), "%s", dd);
    return 1;
}

static double round2(double x) { return isfinite(x) ? rint(x * 100.0) / 100.0 : x; }

int qc_macro_get_regime_json(const char *data_dir, qc_sb_t *out) {
    if (out == NULL) return -1;
    int64_t fetched_at = 0;
    qc_macro_series_t series;
    const int has_cache = qc_macro_load_cache(data_dir, &fetched_at, &series);
    const time_t now = time(NULL);
    const double age = has_cache ? fmax(0.0, (double)(now - (time_t)fetched_at)) : 0.0;
    if (!has_cache) {
        qc_sb_append(out,
                     "{\"status\":\"NOT_CONNECTED\",\"regime\":\"UNKNOWN\",\"color\":\"gray\","
                     "\"vix\":null,\"us10y\":null,\"dxy\":null,\"as_of\":{},"
                     "\"rotation\":\"Not connected: no FRED data available\",\"source\":\"");
        qc_sb_append_json_string(out, QC_MACRO_SOURCE);
        qc_sb_append(out,
                     "\",\"model_note\":\"Fixed-threshold heuristic on FRED daily closes. "
                     "FRED is unreachable and no cached values exist, so no regime is shown.\"}");
        return 0;
    }
    const char *status = age < (double)QC_MACRO_CACHE_TTL_SECONDS ? "OK" : "CACHED";
    const double vix = round2(series.vix);
    const double us10y = round2(series.us10y);
    const double dxy = round2(series.dxy);
    const char *regime = "UNKNOWN", *color = "gray", *rotation = "";
    qc_macro_classify(vix, us10y, dxy, &regime, &color, &rotation);
    qc_sb_t note;
    qc_sb_init(&note);
    qc_sb_append(&note,
                 "Fixed-threshold heuristic: VIX > 25 or US 10Y > 5% is RISK-OFF; "
                 "US 10Y < 3.5% and DXY < 102 is STAGFLATION. Not an econometric model.");
    if (strcmp(status, "CACHED") == 0) {
        qc_sb_appendf(&note, " Showing cached FRED data (%d min old); live fetch failed.",
                      (int)(age / 60.0));
    }
    qc_sb_append(out, "{\"status\":");
    qc_sb_append_json_string(out, status);
    qc_sb_append(out, ",\"regime\":");
    qc_sb_append_json_string(out, regime);
    qc_sb_append(out, ",\"color\":");
    qc_sb_append_json_string(out, color);
    qc_sb_append(out, ",\"vix\":");
    qc_sb_append_json_number(out, vix);
    qc_sb_append(out, ",\"us10y\":");
    qc_sb_append_json_number(out, us10y);
    qc_sb_append(out, ",\"dxy\":");
    qc_sb_append_json_number(out, dxy);
    qc_sb_append(out, ",\"as_of\":{\"vix\":");
    qc_sb_append_json_string(out, series.vix_date);
    qc_sb_append(out, ",\"us10y\":");
    qc_sb_append_json_string(out, series.us10y_date);
    qc_sb_append(out, ",\"dxy\":");
    qc_sb_append_json_string(out, series.dxy_date);
    qc_sb_append(out, "},\"rotation\":");
    qc_sb_append_json_string(out, rotation);
    qc_sb_append(out, ",\"source\":");
    qc_sb_append_json_string(out, QC_MACRO_SOURCE);
    qc_sb_append(out, ",\"model_note\":");
    qc_sb_append_json_string(out, qc_sb_cstr(&note));
    qc_sb_append(out, "}");
    qc_sb_free(&note);
    return 0;
}
