/* Small JSON string builder and flat-object accessors for HTTP/CLI JSON. */
#ifndef QUANTCORE_JSON_H
#define QUANTCORE_JSON_H

#include <stddef.h>

typedef struct {
    char *buf;
    size_t len;
    size_t cap;
} qc_sb_t;

void qc_sb_init(qc_sb_t *sb);
void qc_sb_free(qc_sb_t *sb);
void qc_sb_clear(qc_sb_t *sb);
int qc_sb_append(qc_sb_t *sb, const char *s);
int qc_sb_append_n(qc_sb_t *sb, const char *s, size_t n);
int qc_sb_appendf(qc_sb_t *sb, const char *fmt, ...);
int qc_sb_append_json_string(qc_sb_t *sb, const char *s);
int qc_sb_append_json_number(qc_sb_t *sb, double x);
const char *qc_sb_cstr(const qc_sb_t *sb);

/* Flat JSON object getters. They scan for the first "key": value pair and do
 * not descend into nested objects. Return 1 when the key is present. */
int qc_json_get_string(const char *json, const char *key, char *out, size_t cap);
int qc_json_get_double(const char *json, const char *key, double *out);
int qc_json_get_int(const char *json, const char *key, long *out);
int qc_json_get_bool(const char *json, const char *key, int *out);
int qc_json_get_string_array(const char *json, const char *key, char *items,
                             size_t item_stride, size_t max_items);

#endif /* QUANTCORE_JSON_H */
