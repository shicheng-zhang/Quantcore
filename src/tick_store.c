#include "quantcore/tick_store.h"
#include "quantcore/prediction.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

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

static int exec_sql(qc_tick_store_t *s, const char *sql) {
    char *err = NULL;
    if (sqlite3_exec(s->db, sql, NULL, NULL, &err) != SQLITE_OK) {
        fprintf(stderr, "[tick_store] sql error: %s\n", err != NULL ? err : sqlite3_errmsg(s->db));
        sqlite3_free(err);
        return -1;
    }
    return 0;
}

int qc_tick_store_open(qc_tick_store_t *store, const char *db_path) {
    if (store == NULL) return -1;
    memset(store, 0, sizeof(*store));
    if (db_path == NULL) db_path = ":memory:";
    if (strcmp(db_path, ":memory:") != 0) mkdir_parents(db_path);
    if (sqlite3_open(db_path, &store->db) != SQLITE_OK) {
        if (store->db != NULL) sqlite3_close(store->db);
        store->db = NULL;
        return -1;
    }
    sqlite3_busy_timeout(store->db, 5000);
    pthread_mutex_init(&store->mutex, NULL);
    if (exec_sql(store,
                 "CREATE TABLE IF NOT EXISTS ticks (symbol TEXT, ts_ns INTEGER, price REAL,"
                 " volume REAL, side TEXT);"
                 "CREATE INDEX IF NOT EXISTS idx_ticks_symbol_ts ON ticks (symbol, ts_ns);"
                 "CREATE TABLE IF NOT EXISTS bars_1m (symbol TEXT, ts_ns INTEGER, open REAL,"
                 " high REAL, low REAL, close REAL, volume REAL);"
                 "CREATE INDEX IF NOT EXISTS idx_bars_symbol_ts ON bars_1m (symbol, ts_ns);"
                 "CREATE TABLE IF NOT EXISTS tod_volume (symbol TEXT, slot INTEGER,"
                 " avg_volume REAL, PRIMARY KEY (symbol, slot));") != 0) {
        qc_tick_store_close(store);
        return -1;
    }
    return 0;
}

void qc_tick_store_close(qc_tick_store_t *store) {
    if (store == NULL) return;
    if (store->db != NULL) {
        sqlite3_close(store->db);
        store->db = NULL;
    }
    pthread_mutex_destroy(&store->mutex);
}

/* Rebuilds bars_1m for a symbol from the ticks table. Caller holds the mutex. */
static int rebuild_1m(qc_tick_store_t *store, const char *symbol) {
    if (exec_sql(store, "BEGIN IMMEDIATE;") != 0) return -1;
    sqlite3_stmt *del = NULL;
    if (sqlite3_prepare_v2(store->db, "DELETE FROM bars_1m WHERE symbol = ?", -1, &del, NULL) == SQLITE_OK) {
        sqlite3_bind_text(del, 1, symbol, -1, SQLITE_TRANSIENT);
        sqlite3_step(del);
        sqlite3_finalize(del);
    }
    sqlite3_stmt *sel = NULL, *ins = NULL;
    const int ok_sel = sqlite3_prepare_v2(store->db,
                                          "SELECT ts_ns, price, volume FROM ticks WHERE symbol = ?"
                                          " ORDER BY ts_ns",
                                          -1, &sel, NULL) == SQLITE_OK;
    const int ok_ins = ok_sel && sqlite3_prepare_v2(store->db,
                                                    "INSERT INTO bars_1m (symbol, ts_ns, open, high, low,"
                                                    " close, volume) VALUES (?, ?, ?, ?, ?, ?, ?)",
                                                    -1, &ins, NULL) == SQLITE_OK;
    if (!ok_sel || !ok_ins) {
        if (sel) sqlite3_finalize(sel);
        if (ins) sqlite3_finalize(ins);
        exec_sql(store, "ROLLBACK;");
        return -1;
    }
    sqlite3_bind_text(sel, 1, symbol, -1, SQLITE_TRANSIENT);
    int have_bar = 0;
    int64_t bar_ts = 0;
    double o = 0, h = 0, l = 0, c = 0, v = 0;
    while (sqlite3_step(sel) == SQLITE_ROW) {
        const int64_t ts = sqlite3_column_int64(sel, 0);
        const double price = sqlite3_column_double(sel, 1);
        const double volume = sqlite3_column_double(sel, 2);
        const int64_t bucket = ts / QC_TICK_DEFAULT_INTERVAL_NS * QC_TICK_DEFAULT_INTERVAL_NS;
        if (!have_bar || bucket != bar_ts) {
            if (have_bar) {
                sqlite3_reset(ins);
                sqlite3_bind_text(ins, 1, symbol, -1, SQLITE_TRANSIENT);
                sqlite3_bind_int64(ins, 2, bar_ts);
                sqlite3_bind_double(ins, 3, o);
                sqlite3_bind_double(ins, 4, h);
                sqlite3_bind_double(ins, 5, l);
                sqlite3_bind_double(ins, 6, c);
                sqlite3_bind_double(ins, 7, v);
                sqlite3_step(ins);
                sqlite3_clear_bindings(ins);
            }
            bar_ts = bucket;
            o = h = l = c = price;
            v = volume;
            have_bar = 1;
        } else {
            if (price > h) h = price;
            if (price < l) l = price;
            c = price;
            v += volume;
        }
    }
    if (have_bar) {
        sqlite3_reset(ins);
        sqlite3_bind_text(ins, 1, symbol, -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(ins, 2, bar_ts);
        sqlite3_bind_double(ins, 3, o);
        sqlite3_bind_double(ins, 4, h);
        sqlite3_bind_double(ins, 5, l);
        sqlite3_bind_double(ins, 6, c);
        sqlite3_bind_double(ins, 7, v);
        sqlite3_step(ins);
    }
    sqlite3_finalize(sel);
    sqlite3_finalize(ins);
    return exec_sql(store, "COMMIT;");
}

int qc_tick_store_insert_ticks(qc_tick_store_t *store, const char *symbol, const qc_tick_t *ticks,
                               size_t n) {
    if (store == NULL || store->db == NULL || symbol == NULL || (ticks == NULL && n > 0)) return -1;
    char sym[QC_MAX_SYMBOL];
    snprintf(sym, sizeof(sym), "%s", symbol);
    for (char *p = sym; *p; ++p) {
        if (*p >= 'a' && *p <= 'z') *p = (char)(*p - 'a' + 'A');
    }
    pthread_mutex_lock(&store->mutex);
    if (exec_sql(store, "BEGIN IMMEDIATE;") != 0) {
        pthread_mutex_unlock(&store->mutex);
        return -1;
    }
    sqlite3_stmt *ins = NULL;
    int rc = -1;
    if (sqlite3_prepare_v2(store->db,
                           "INSERT INTO ticks (symbol, ts_ns, price, volume, side) VALUES (?, ?, ?, ?, ?)",
                           -1, &ins, NULL) == SQLITE_OK) {
        for (size_t i = 0; i < n; ++i) {
            sqlite3_reset(ins);
            sqlite3_bind_text(ins, 1, sym, -1, SQLITE_TRANSIENT);
            sqlite3_bind_int64(ins, 2, ticks[i].timestamp_ns);
            sqlite3_bind_double(ins, 3, ticks[i].price);
            sqlite3_bind_double(ins, 4, ticks[i].volume);
            sqlite3_bind_text(ins, 5, "UNKNOWN", -1, SQLITE_STATIC);
            if (sqlite3_step(ins) != SQLITE_DONE) break;
        }
        sqlite3_finalize(ins);
        rc = exec_sql(store, "COMMIT;");
    } else {
        exec_sql(store, "ROLLBACK;");
    }
    if (rc == 0) rc = rebuild_1m(store, sym);
    pthread_mutex_unlock(&store->mutex);
    return rc;
}

int qc_tick_store_get_ticks(qc_tick_store_t *store, const char *symbol, int64_t start_ns,
                            int64_t end_ns, int filter_range, qc_tick_t *out, size_t cap,
                            size_t *n_out) {
    if (store == NULL || store->db == NULL || symbol == NULL || out == NULL || n_out == NULL) return -1;
    *n_out = 0;
    char sym[QC_MAX_SYMBOL];
    snprintf(sym, sizeof(sym), "%s", symbol);
    for (char *p = sym; *p; ++p)
        if (*p >= 'a' && *p <= 'z') *p = (char)(*p - 'a' + 'A');
    const char *sql = filter_range
                          ? "SELECT ts_ns, price, volume FROM ticks WHERE symbol = ? AND ts_ns >= ?"
                            " AND ts_ns <= ? ORDER BY ts_ns"
                          : "SELECT ts_ns, price, volume FROM ticks WHERE symbol = ? ORDER BY ts_ns";
    pthread_mutex_lock(&store->mutex);
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(store->db, sql, -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_text(st, 1, sym, -1, SQLITE_TRANSIENT);
        if (filter_range) {
            sqlite3_bind_int64(st, 2, start_ns);
            sqlite3_bind_int64(st, 3, end_ns);
        }
        while (sqlite3_step(st) == SQLITE_ROW && *n_out < cap) {
            qc_tick_t *t = &out[*n_out];
            memset(t, 0, sizeof(*t));
            snprintf(t->symbol, sizeof(t->symbol), "%s", sym);
            t->timestamp_ns = sqlite3_column_int64(st, 0);
            t->price = sqlite3_column_double(st, 1);
            t->volume = sqlite3_column_double(st, 2);
            ++(*n_out);
        }
        sqlite3_finalize(st);
    }
    pthread_mutex_unlock(&store->mutex);
    return 0;
}

int qc_tick_store_get_bars(qc_tick_store_t *store, const char *symbol, int64_t interval_ns,
                           int64_t session_start_ns, int64_t session_end_ns, int filter_session,
                           qc_bar_t *out, size_t cap, size_t *n_out) {
    if (store == NULL || store->db == NULL || symbol == NULL || out == NULL || n_out == NULL) return -1;
    *n_out = 0;
    if (interval_ns <= 0) interval_ns = QC_TICK_DEFAULT_INTERVAL_NS;
    char sym[QC_MAX_SYMBOL];
    snprintf(sym, sizeof(sym), "%s", symbol);
    for (char *p = sym; *p; ++p)
        if (*p >= 'a' && *p <= 'z') *p = (char)(*p - 'a' + 'A');

    pthread_mutex_lock(&store->mutex);
    sqlite3_stmt *st = NULL;
    const char *sql =
        filter_session
            ? "SELECT ts_ns, open, high, low, close, volume FROM bars_1m WHERE symbol = ?"
              " AND ts_ns >= ? AND ts_ns <= ? ORDER BY ts_ns"
            : "SELECT ts_ns, open, high, low, close, volume FROM bars_1m WHERE symbol = ? ORDER BY ts_ns";
    if (sqlite3_prepare_v2(store->db, sql, -1, &st, NULL) != SQLITE_OK) {
        pthread_mutex_unlock(&store->mutex);
        return -1;
    }
    sqlite3_bind_text(st, 1, sym, -1, SQLITE_TRANSIENT);
    if (filter_session) {
        sqlite3_bind_int64(st, 2, session_start_ns);
        sqlite3_bind_int64(st, 3, session_end_ns);
    }
    int have = 0;
    int64_t bucket = 0;
    qc_bar_t cur;
    memset(&cur, 0, sizeof(cur));
    while (sqlite3_step(st) == SQLITE_ROW) {
        const int64_t ts = sqlite3_column_int64(st, 0);
        const double o = sqlite3_column_double(st, 1);
        const double h = sqlite3_column_double(st, 2);
        const double l = sqlite3_column_double(st, 3);
        const double c = sqlite3_column_double(st, 4);
        const double v = sqlite3_column_double(st, 5);
        const int64_t b = interval_ns == QC_TICK_DEFAULT_INTERVAL_NS
                              ? ts
                              : ts / interval_ns * interval_ns;
        int fresh = 0;
        if (!have || b != bucket) {
            if (have && *n_out < cap) out[(*n_out)++] = cur;
            bucket = b;
            cur.timestamp_ns = b;
            cur.open = cur.high = cur.low = cur.close = 0;
            cur.volume = 0;
            have = 1;
            fresh = 1;
        }
        if (fresh) {
            cur.open = o;
            cur.high = h;
            cur.low = l;
            cur.close = c;
        } else {
            if (h > cur.high) cur.high = h;
            if (l < cur.low) cur.low = l;
            cur.close = c;
        }
        cur.volume += v;
    }
    if (have && *n_out < cap) out[(*n_out)++] = cur;
    sqlite3_finalize(st);
    pthread_mutex_unlock(&store->mutex);
    return 0;
}

int qc_tick_store_volume_profile(qc_tick_store_t *store, const char *symbol, int64_t start_ns,
                                 int64_t end_ns, int filter_range, int bins,
                                 qc_volume_profile_t *out) {
    if (store == NULL || symbol == NULL || out == NULL || bins < 1 || bins > QC_MAX_VP_BINS) return -1;
    size_t cap = 256, n = 0;
    qc_bar_t *bars = NULL;
    for (;;) {
        qc_bar_t *nb = realloc(bars, cap * sizeof(*bars));
        if (nb == NULL) {
            free(bars);
            return -1;
        }
        bars = nb;
        if (qc_tick_store_get_bars(store, symbol, QC_TICK_DEFAULT_INTERVAL_NS, start_ns, end_ns,
                                   filter_range, bars, cap, &n) != 0) {
            free(bars);
            return -1;
        }
        if (n < cap) break;
        cap *= 2;
    }
    if (n == 0) {
        free(bars);
        memset(out, 0, sizeof(*out));
        return 0;
    }
    double *prices = malloc(n * sizeof(double));
    double *vols = malloc(n * sizeof(double));
    if (!prices || !vols) {
        free(prices);
        free(vols);
        free(bars);
        return -1;
    }
    for (size_t i = 0; i < n; ++i) {
        prices[i] = bars[i].close;
        vols[i] = bars[i].volume;
    }
    const int rc = qc_predict_volume_profile(prices, vols, n, bins, out);
    free(prices);
    free(vols);
    free(bars);
    return rc;
}

int qc_tick_store_update_tod(qc_tick_store_t *store, const char *symbol) {
    if (store == NULL || store->db == NULL || symbol == NULL) return -1;
    char sym[QC_MAX_SYMBOL];
    snprintf(sym, sizeof(sym), "%s", symbol);
    for (char *p = sym; *p; ++p)
        if (*p >= 'a' && *p <= 'z') *p = (char)(*p - 'a' + 'A');
    pthread_mutex_lock(&store->mutex);
    const char *sql =
        "INSERT OR REPLACE INTO tod_volume (symbol, slot, avg_volume) "
        "SELECT ?, (CAST(strftime('%H', ts_ns / 1000000000, 'unixepoch') AS INTEGER) * 60 + "
        "CAST(strftime('%M', ts_ns / 1000000000, 'unixepoch') AS INTEGER)) / 5, AVG(volume) "
        "FROM bars_1m WHERE symbol = ? GROUP BY 2";
    sqlite3_stmt *st = NULL;
    int rc = -1;
    if (sqlite3_prepare_v2(store->db, sql, -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_text(st, 1, sym, -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 2, sym, -1, SQLITE_TRANSIENT);
        if (sqlite3_step(st) == SQLITE_DONE) rc = 0;
        sqlite3_finalize(st);
    }
    pthread_mutex_unlock(&store->mutex);
    return rc;
}

double qc_tick_store_get_rvol(qc_tick_store_t *store, const char *symbol, double current_volume,
                              int slot) {
    if (store == NULL || store->db == NULL || symbol == NULL) return 1.0;
    char sym[QC_MAX_SYMBOL];
    snprintf(sym, sizeof(sym), "%s", symbol);
    for (char *p = sym; *p; ++p)
        if (*p >= 'a' && *p <= 'z') *p = (char)(*p - 'a' + 'A');
    double result = 1.0;
    pthread_mutex_lock(&store->mutex);
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(store->db,
                           "SELECT avg_volume FROM tod_volume WHERE symbol = ? AND slot = ?", -1,
                           &st, NULL) == SQLITE_OK) {
        sqlite3_bind_text(st, 1, sym, -1, SQLITE_TRANSIENT);
        sqlite3_bind_int(st, 2, slot);
        if (sqlite3_step(st) == SQLITE_ROW) {
            const double avg = sqlite3_column_double(st, 0);
            if (avg > 0.0) result = current_volume / avg;
        }
        sqlite3_finalize(st);
    }
    pthread_mutex_unlock(&store->mutex);
    return result;
}
