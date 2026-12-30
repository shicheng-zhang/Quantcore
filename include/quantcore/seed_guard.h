/* Seed guard (port of python/quantcore/data/seed_guard.py).
 *
 * Freshness check, boot counter and meta file update. The C server runs the
 * refresh work itself; this module decides whether a reseed is needed and
 * keeps the durable counters in a small JSON file (atomic replace).
 */
#ifndef QUANTCORE_SEED_GUARD_H
#define QUANTCORE_SEED_GUARD_H

#include <stddef.h>

#define QC_SEED_MAX_AGE_DAYS 7.0
#define QC_SEED_MAX_BOOTS 50
#define QC_SEED_REASONS_MAX 160

typedef struct {
    int boot_count;
    double data_age_days;
    int needs_reseed;
    char reasons[QC_SEED_REASONS_MAX];
    int reseeded_symbols;
} qc_seed_status_t;

/* Checks freshness and the boot counter, then updates the meta JSON.
 * Which files count for data age: *.csv (or *.parquet) directly in data_dir.
 * reasons gets a comma-separated list such as "FORCED" or "DATA_STALE (10.0d > 7.0d)". */
int qc_seed_check(const char *meta_path, const char *data_dir, int force, qc_seed_status_t *out);

/* Reads the boot_count / reseed_count integers from the meta file (0 if absent). */
int qc_seed_read_meta(const char *meta_path, int *boot_count, int *reseed_count);

#endif /* QUANTCORE_SEED_GUARD_H */
