/* SQLite tick store (port of python/quantcore/data/tick_store.py).
 *
 * Tables: ticks(symbol, ts_ns, price, volume, side),
 *         bars_1m(symbol, ts_ns, open, high, low, close, volume),
 *         tod_volume(symbol, slot, avg_volume) with slot = UTC minute-of-day / 5.
 */
#ifndef QUANTCORE_TICK_STORE_H
#define QUANTCORE_TICK_STORE_H

#include "types.h"
#include <pthread.h>
#include <sqlite3.h>

#define QC_TICK_DEFAULT_INTERVAL_NS 60000000000LL

typedef struct {
    sqlite3 *db;
    pthread_mutex_t mutex;
} qc_tick_store_t;

int qc_tick_store_open(qc_tick_store_t *store, const char *db_path);
void qc_tick_store_close(qc_tick_store_t *store);

/* Inserts ticks and rebuilds the 1-minute bars for that symbol. */
int qc_tick_store_insert_ticks(qc_tick_store_t *store, const char *symbol, const qc_tick_t *ticks,
                               size_t n);

/* Returns ticks ordered by ts_ns. filter_range = 0 ignores start_ns/end_ns. */
int qc_tick_store_get_ticks(qc_tick_store_t *store, const char *symbol, int64_t start_ns,
                            int64_t end_ns, int filter_range, qc_tick_t *out, size_t cap,
                            size_t *n_out);

/* Aggregates 1-minute bars to interval_ns. filter_session = 0 ignores the
 * session bounds. Returned bar ts_ns is the bucket start. */
int qc_tick_store_get_bars(qc_tick_store_t *store, const char *symbol, int64_t interval_ns,
                           int64_t session_start_ns, int64_t session_end_ns, int filter_session,
                           qc_bar_t *out, size_t cap, size_t *n_out);

/* Volume profile of 1-minute closes over [start_ns, end_ns]. */
int qc_tick_store_volume_profile(qc_tick_store_t *store, const char *symbol, int64_t start_ns,
                                 int64_t end_ns, int filter_range, int bins,
                                 qc_volume_profile_t *out);

/* Recomputes tod_volume for a symbol from its 1-minute bars. */
int qc_tick_store_update_tod(qc_tick_store_t *store, const char *symbol);

/* current volume / average volume at the same 5-minute slot (1.0 if absent). */
double qc_tick_store_get_rvol(qc_tick_store_t *store, const char *symbol, double current_volume,
                              int slot);

#endif /* QUANTCORE_TICK_STORE_H */
