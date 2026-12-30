#include "quantcore/paper_ledger.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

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

static int64_t realtime_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (int64_t)ts.tv_sec * 1000000000LL + (int64_t)ts.tv_nsec;
}

static int exec_sql(qc_paper_ledger_t *l, const char *sql) {
    char *err = NULL;
    const int rc = sqlite3_exec(l->db, sql, NULL, NULL, &err);
    if (rc != SQLITE_OK) {
        fprintf(stderr, "[ledger] sql error: %s\n", err != NULL ? err : sqlite3_errmsg(l->db));
        sqlite3_free(err);
        return -1;
    }
    return 0;
}

int qc_ledger_open(qc_paper_ledger_t *ledger, const char *db_path) {
    if (ledger == NULL) return -1;
    memset(ledger, 0, sizeof(*ledger));
    if (db_path == NULL) db_path = ":memory:";
    if (strcmp(db_path, ":memory:") != 0) mkdir_parents(db_path);
    if (sqlite3_open(db_path, &ledger->db) != SQLITE_OK) {
        fprintf(stderr, "[ledger] open failed: %s\n", sqlite3_errmsg(ledger->db));
        if (ledger->db != NULL) sqlite3_close(ledger->db);
        ledger->db = NULL;
        return -1;
    }
    sqlite3_busy_timeout(ledger->db, 5000);
    pthread_mutex_init(&ledger->mutex, NULL);
    if (exec_sql(ledger,
                 "CREATE TABLE IF NOT EXISTS account (cash DOUBLE, initial_cash DOUBLE);"
                 "CREATE TABLE IF NOT EXISTS positions (symbol VARCHAR PRIMARY KEY, qty DOUBLE,"
                 " avg_cost DOUBLE, opened_ts BIGINT DEFAULT 0);"
                 "CREATE TABLE IF NOT EXISTS trades (ts TIMESTAMP, symbol VARCHAR, side VARCHAR,"
                 " qty DOUBLE, price DOUBLE, slippage_bps DOUBLE, commission DOUBLE);") != 0) {
        qc_ledger_close(ledger);
        return -1;
    }
    /* Older ledgers may predate opened_ts. */
    sqlite3_exec(ledger->db, "ALTER TABLE positions ADD COLUMN opened_ts BIGINT DEFAULT 0;",
                 NULL, NULL, NULL);

    pthread_mutex_lock(&ledger->mutex);
    sqlite3_stmt *st = NULL;
    int count = 0;
    if (sqlite3_prepare_v2(ledger->db, "SELECT count(*) FROM account", -1, &st, NULL) == SQLITE_OK) {
        if (sqlite3_step(st) == SQLITE_ROW) count = sqlite3_column_int(st, 0);
        sqlite3_finalize(st);
    }
    if (count == 0) {
        char sql[128];
        snprintf(sql, sizeof(sql), "INSERT INTO account VALUES (%.1f, %.1f);",
                 QC_LEDGER_DEFAULT_CASH, QC_LEDGER_DEFAULT_CASH);
        exec_sql(ledger, sql);
    }
    pthread_mutex_unlock(&ledger->mutex);
    return 0;
}

void qc_ledger_close(qc_paper_ledger_t *ledger) {
    if (ledger == NULL) return;
    if (ledger->db != NULL) {
        sqlite3_close(ledger->db);
        ledger->db = NULL;
    }
    pthread_mutex_destroy(&ledger->mutex);
}

int qc_ledger_get_state(qc_paper_ledger_t *ledger, qc_ledger_state_t *out) {
    if (ledger == NULL || out == NULL || ledger->db == NULL) return -1;
    memset(out, 0, sizeof(*out));
    out->cash = QC_LEDGER_DEFAULT_CASH;
    out->initial_cash = QC_LEDGER_DEFAULT_CASH;
    pthread_mutex_lock(&ledger->mutex);
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(ledger->db, "SELECT cash, initial_cash FROM account LIMIT 1", -1, &st,
                           NULL) == SQLITE_OK) {
        if (sqlite3_step(st) == SQLITE_ROW) {
            out->cash = sqlite3_column_double(st, 0);
            out->initial_cash = sqlite3_column_double(st, 1);
        }
        sqlite3_finalize(st);
    }
    if (sqlite3_prepare_v2(ledger->db,
                           "SELECT symbol, qty, avg_cost FROM positions WHERE qty != 0 ORDER BY symbol",
                           -1, &st, NULL) == SQLITE_OK) {
        while (sqlite3_step(st) == SQLITE_ROW && out->n_positions < QC_LEDGER_MAX_POSITIONS) {
            qc_ledger_pos_row_t *p = &out->positions[out->n_positions];
            snprintf(p->symbol, sizeof(p->symbol), "%s", (const char *)sqlite3_column_text(st, 0));
            p->qty = sqlite3_column_double(st, 1);
            p->avg_cost = sqlite3_column_double(st, 2);
            ++out->n_positions;
        }
        sqlite3_finalize(st);
    }
    pthread_mutex_unlock(&ledger->mutex);
    return 0;
}

void qc_ledger_reset(qc_paper_ledger_t *ledger) {
    if (ledger == NULL || ledger->db == NULL) return;
    pthread_mutex_lock(&ledger->mutex);
    exec_sql(ledger, "DELETE FROM positions; DELETE FROM trades;"
                     "UPDATE account SET cash = initial_cash;");
    pthread_mutex_unlock(&ledger->mutex);
}

int qc_ledger_execute_fill(qc_paper_ledger_t *ledger, const char *symbol, const char *side,
                           double qty, double price, double slip_bps, double commission,
                           double *out_realized_pnl) {
    if (ledger == NULL || ledger->db == NULL || symbol == NULL || side == NULL || qty <= 0.0) return -1;
    const int is_buy = strcmp(side, "BUY") == 0;
    const int is_sell = strcmp(side, "SELL") == 0;
    if (!is_buy && !is_sell) return -1;
    if (out_realized_pnl != NULL) *out_realized_pnl = 0.0;

    const double cost = qty * price;
    double realized = 0.0;
    int rc = -1;
    pthread_mutex_lock(&ledger->mutex);
    if (exec_sql(ledger, "BEGIN IMMEDIATE;") != 0) {
        pthread_mutex_unlock(&ledger->mutex);
        return -1;
    }

    sqlite3_stmt *st = NULL;
    double curr_qty = 0.0, curr_avg = 0.0;
    int64_t opened_ts = 0;
    if (sqlite3_prepare_v2(ledger->db, "SELECT qty, avg_cost, opened_ts FROM positions WHERE symbol = ?",
                           -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_text(st, 1, symbol, -1, SQLITE_TRANSIENT);
        if (sqlite3_step(st) == SQLITE_ROW) {
            curr_qty = sqlite3_column_double(st, 0);
            curr_avg = sqlite3_column_double(st, 1);
            opened_ts = (int64_t)sqlite3_column_int64(st, 2);
        }
        sqlite3_finalize(st);
    }
    const int64_t now_ns = realtime_ns();
    double new_qty, new_avg = curr_avg;
    int64_t new_opened = opened_ts;

    if (is_buy) {
        if (curr_qty < 0.0) {
            const double closing = fmin(qty, -curr_qty);
            realized = (curr_avg - price) * closing;
            new_qty = curr_qty + qty;
            if (new_qty < 0.0) {
                new_avg = curr_avg;
            } else if (new_qty == 0.0) {
                new_avg = 0.0;
                new_opened = 0;
            } else {
                /* Flip from short to long: the long leg starts at this fill. */
                new_avg = price;
                new_opened = now_ns;
            }
        } else {
            new_qty = curr_qty + qty;
            new_avg = new_qty > 0.0 ? ((curr_qty * curr_avg) + cost) / new_qty : price;
            if (curr_qty == 0.0) new_opened = now_ns;
        }
    } else {
        if (curr_qty > 0.0) {
            const double closing = fmin(qty, curr_qty);
            realized = (price - curr_avg) * closing;
            new_qty = curr_qty - qty;
            if (new_qty < 0.0) {
                /* Flip from long to short: the short leg starts at this fill. */
                new_avg = price;
                new_opened = now_ns;
            } else if (new_qty == 0.0) {
                new_avg = curr_avg;
                new_opened = 0;
            }
        } else {
            new_qty = curr_qty - qty;
            const double abs_new = fabs(new_qty);
            new_avg = abs_new > 0.0 ? ((fabs(curr_qty) * curr_avg) + cost) / abs_new : 0.0;
            if (new_qty < 0.0 && curr_qty >= 0.0) new_opened = now_ns;
        }
    }

    const char *cash_sql = is_buy ? "UPDATE account SET cash = cash - ?" : "UPDATE account SET cash = cash + ?";
    if (sqlite3_prepare_v2(ledger->db, cash_sql, -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_double(st, 1, is_buy ? cost + commission : cost - commission);
        sqlite3_step(st);
        sqlite3_finalize(st);
        st = NULL;

        if (sqlite3_prepare_v2(ledger->db,
                               "INSERT INTO positions (symbol, qty, avg_cost, opened_ts) VALUES (?, ?, ?, ?)"
                               " ON CONFLICT(symbol) DO UPDATE SET qty = excluded.qty,"
                               " avg_cost = excluded.avg_cost, opened_ts = excluded.opened_ts",
                               -1, &st, NULL) == SQLITE_OK) {
            sqlite3_bind_text(st, 1, symbol, -1, SQLITE_TRANSIENT);
            sqlite3_bind_double(st, 2, new_qty);
            sqlite3_bind_double(st, 3, new_avg);
            sqlite3_bind_int64(st, 4, new_opened);
            const int prc = sqlite3_step(st);
            sqlite3_finalize(st);
            st = NULL;
            if (prc == SQLITE_DONE) {
                if (sqlite3_prepare_v2(ledger->db,
                                       "INSERT INTO trades (ts, symbol, side, qty, price, slippage_bps, commission)"
                                       " VALUES (strftime('%Y-%m-%d %H:%M:%f', 'now'), ?, ?, ?, ?, ?, ?)",
                                       -1, &st, NULL) == SQLITE_OK) {
                    sqlite3_bind_text(st, 1, symbol, -1, SQLITE_TRANSIENT);
                    sqlite3_bind_text(st, 2, side, -1, SQLITE_TRANSIENT);
                    sqlite3_bind_double(st, 3, qty);
                    sqlite3_bind_double(st, 4, price);
                    sqlite3_bind_double(st, 5, slip_bps);
                    sqlite3_bind_double(st, 6, commission);
                    if (sqlite3_step(st) == SQLITE_DONE) rc = 0;
                    sqlite3_finalize(st);
                    st = NULL;
                }
            }
        }
    }
    if (rc == 0) {
        exec_sql(ledger, "COMMIT;");
        if (out_realized_pnl != NULL) *out_realized_pnl = realized;
    } else {
        sqlite3_exec(ledger->db, "ROLLBACK;", NULL, NULL, NULL);
    }
    pthread_mutex_unlock(&ledger->mutex);
    return rc;
}

int qc_ledger_get_open_positions(qc_paper_ledger_t *ledger, qc_ledger_position_t *out,
                                 size_t cap, size_t *n_out) {
    if (ledger == NULL || out == NULL || n_out == NULL) return -1;
    *n_out = 0;
    pthread_mutex_lock(&ledger->mutex);
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(ledger->db,
                           "SELECT symbol, qty, avg_cost, opened_ts FROM positions WHERE qty != 0"
                           " ORDER BY symbol",
                           -1, &st, NULL) == SQLITE_OK) {
        while (sqlite3_step(st) == SQLITE_ROW && *n_out < cap) {
            qc_ledger_position_t *p = &out[*n_out];
            snprintf(p->symbol, sizeof(p->symbol), "%s", (const char *)sqlite3_column_text(st, 0));
            p->qty = sqlite3_column_double(st, 1);
            p->avg_cost = sqlite3_column_double(st, 2);
            p->opened_ts = (int64_t)sqlite3_column_int64(st, 3);
            ++(*n_out);
        }
        sqlite3_finalize(st);
    }
    pthread_mutex_unlock(&ledger->mutex);
    return 0;
}

int qc_ledger_recent_trades(qc_paper_ledger_t *ledger, int limit, qc_trade_row_t *out,
                            size_t cap, size_t *n_out) {
    if (ledger == NULL || out == NULL || n_out == NULL || limit < 1) return -1;
    *n_out = 0;
    pthread_mutex_lock(&ledger->mutex);
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(ledger->db,
                           "SELECT ts, symbol, side, qty, price, slippage_bps, commission FROM trades"
                           " ORDER BY rowid DESC LIMIT ?",
                           -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_int(st, 1, limit);
        while (sqlite3_step(st) == SQLITE_ROW && *n_out < cap) {
            qc_trade_row_t *t = &out[*n_out];
            memset(t, 0, sizeof(*t));
            snprintf(t->ts, sizeof(t->ts), "%s", (const char *)sqlite3_column_text(st, 0));
            snprintf(t->symbol, sizeof(t->symbol), "%s", (const char *)sqlite3_column_text(st, 1));
            snprintf(t->side, sizeof(t->side), "%s", (const char *)sqlite3_column_text(st, 2));
            t->qty = sqlite3_column_double(st, 3);
            t->price = sqlite3_column_double(st, 4);
            t->slippage_bps = sqlite3_column_double(st, 5);
            t->commission = sqlite3_column_double(st, 6);
            ++(*n_out);
        }
        sqlite3_finalize(st);
    }
    pthread_mutex_unlock(&ledger->mutex);
    return 0;
}

int qc_ledger_trade_count(qc_paper_ledger_t *ledger) {
    if (ledger == NULL || ledger->db == NULL) return 0;
    int count = 0;
    pthread_mutex_lock(&ledger->mutex);
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(ledger->db, "SELECT count(*) FROM trades", -1, &st, NULL) == SQLITE_OK) {
        if (sqlite3_step(st) == SQLITE_ROW) count = sqlite3_column_int(st, 0);
        sqlite3_finalize(st);
    }
    pthread_mutex_unlock(&ledger->mutex);
    return count;
}

int qc_ledger_avg_slippage(qc_paper_ledger_t *ledger, double *out_avg, int *out_count) {
    if (ledger == NULL || ledger->db == NULL || out_avg == NULL || out_count == NULL) return -1;
    *out_avg = 0.0;
    *out_count = 0;
    pthread_mutex_lock(&ledger->mutex);
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(ledger->db,
                           "SELECT avg(slippage_bps), count(slippage_bps) FROM trades WHERE slippage_bps IS NOT NULL",
                           -1, &st, NULL) == SQLITE_OK) {
        if (sqlite3_step(st) == SQLITE_ROW) {
            *out_avg = sqlite3_column_double(st, 0);
            *out_count = sqlite3_column_int(st, 1);
        }
        sqlite3_finalize(st);
    }
    pthread_mutex_unlock(&ledger->mutex);
    return *out_count > 0 ? 0 : -1;
}
