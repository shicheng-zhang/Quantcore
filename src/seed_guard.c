#include "quantcore/seed_guard.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static void mkdir_parents(const char *path) {
    if (path == NULL) return;
    char buf[512];
    snprintf(buf, sizeof(buf), "%s", path);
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

static char *read_file(const char *path) {
    FILE *f = fopen(path, "rb");
    if (f == NULL) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return NULL;
    }
    const long sz = ftell(f);
    if (sz < 0 || sz > 1024 * 1024) {
        fclose(f);
        return NULL;
    }
    rewind(f);
    char *buf = malloc((size_t)sz + 1);
    if (buf == NULL) {
        fclose(f);
        return NULL;
    }
    const size_t rd = fread(buf, 1, (size_t)sz, f);
    buf[rd] = '\0';
    fclose(f);
    return buf;
}

static int json_int(const char *json, const char *key, int fallback) {
    if (json == NULL) return fallback;
    char pattern[64];
    snprintf(pattern, sizeof(pattern), "\"%s\"", key);
    const char *p = strstr(json, pattern);
    if (p == NULL) return fallback;
    p = strchr(p + strlen(pattern), ':');
    if (p == NULL) return fallback;
    ++p;
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') ++p;
    char *end = NULL;
    const long v = strtol(p, &end, 10);
    if (end == p) return fallback;
    return (int)v;
}

int qc_seed_read_meta(const char *meta_path, int *boot_count, int *reseed_count) {
    if (meta_path == NULL || boot_count == NULL || reseed_count == NULL) return -1;
    char *json = read_file(meta_path);
    *boot_count = json_int(json, "boot_count", 0);
    *reseed_count = json_int(json, "reseed_count", 0);
    free(json);
    return 0;
}

static double oldest_data_age_days(const char *data_dir) {
    DIR *dir = opendir(data_dir);
    if (dir == NULL) return 999.0;
    double oldest_age = -1.0;
    const time_t now = time(NULL);
    struct dirent *ent;
    while ((ent = readdir(dir)) != NULL) {
        const size_t len = strlen(ent->d_name);
        const int is_csv = len > 4 && strcmp(ent->d_name + len - 4, ".csv") == 0;
        const int is_parquet = len > 8 && strcmp(ent->d_name + len - 8, ".parquet") == 0;
        if (!is_csv && !is_parquet) continue;
        char path[768];
        snprintf(path, sizeof(path), "%s/%s", data_dir, ent->d_name);
        struct stat st;
        if (stat(path, &st) != 0) continue;
        const double age = (double)(now - st.st_mtime) / 86400.0;
        if (age > oldest_age) oldest_age = age;
    }
    closedir(dir);
    return oldest_age < 0.0 ? 999.0 : oldest_age;
}

int qc_seed_check(const char *meta_path, const char *data_dir, int force, qc_seed_status_t *out) {
    if (meta_path == NULL || data_dir == NULL || out == NULL) return -1;
    memset(out, 0, sizeof(*out));

    char *json = read_file(meta_path);
    int boot_count = json_int(json, "boot_count", 0) + 1;
    int reseed_count = json_int(json, "reseed_count", 0);
    free(json);

    const double age = oldest_data_age_days(data_dir);
    const int observed_boot = boot_count;
    out->boot_count = observed_boot;
    out->data_age_days = age;
    const int stale = age > QC_SEED_MAX_AGE_DAYS;
    const int boot_limit = boot_count > QC_SEED_MAX_BOOTS;
    out->needs_reseed = force || stale || boot_limit;

    char reasons[QC_SEED_REASONS_MAX] = "";
    if (force) snprintf(reasons + strlen(reasons), sizeof(reasons) - strlen(reasons), "%sFORCED", reasons[0] ? ", " : "");
    if (stale) {
        snprintf(reasons + strlen(reasons), sizeof(reasons) - strlen(reasons),
                 "%sDATA_STALE (%.1fd > %.1fd)", reasons[0] ? ", " : "", age,
                 (double)QC_SEED_MAX_AGE_DAYS);
    }
    if (boot_limit) {
        snprintf(reasons + strlen(reasons), sizeof(reasons) - strlen(reasons),
                 "%sBOOT_LIMIT (%d > %d)", reasons[0] ? ", " : "", boot_count, QC_SEED_MAX_BOOTS);
    }
    snprintf(out->reasons, sizeof(out->reasons), "%s", reasons);

    int saved_boot = observed_boot;
    if (out->needs_reseed) {
        ++reseed_count;
        saved_boot = 0;
    }

    mkdir_parents(meta_path);
    char tmp_path[600];
    snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", meta_path);
    FILE *f = fopen(tmp_path, "w");
    if (f == NULL) return -1;
    time_t now = time(NULL);
    struct tm tm_now;
    gmtime_r(&now, &tm_now);
    char stamp[32];
    strftime(stamp, sizeof(stamp), "%Y-%m-%dT%H:%M:%SZ", &tm_now);
    fprintf(f, "{\n  \"boot_count\": %d,\n  \"reseed_count\": %d,\n  \"last_seed\": \"%s\",\n"
               "  \"data_age_days\": %.2f\n}\n",
            saved_boot, reseed_count, out->needs_reseed ? stamp : "", age);
    fflush(f);
    fsync(fileno(f));
    fclose(f);
    if (rename(tmp_path, meta_path) != 0) {
        remove(tmp_path);
        return -1;
    }
    return 0;
}
