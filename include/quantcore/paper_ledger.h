/* SQLite paper-trading ledger (port of python/quantcore/broker/paper_ledger.py).
 *
 * Same logical tables as the DuckDB ledger:
 *   account(cash, initial_cash)
 *   positions(symbol PRIMARY KEY, qty, avg_cost, opened_ts)
 *   trades(ts, symbol, side, qty, price, slippage_bps, commission)
 *
 * One connection guarded by a pthread mutex (single-writer lock).
 *
 * Fix vs Python: average cost is tracked for short positions too, so
 * `out_realized_pnl` from execute_fill is correct when a short is covered.
 */
#ifndef QUANTCORE_PAPER_LEDGER_H
#define QUANTCORE_PAPER_LEDGER_H

#include "types.h"
#include <pthread.h>
#include <sqlite3.h>

#define QC_LEDGER_MAX_POSITIONS 64
#define QC_LEDGER_DEFAULT_CASH 1000000.0

typedef struct {
    char symbol[QC_MAX_SYMBOL];
    double qty;
    double avg_cost;
} qc_ledger_pos_row_t;

typedef struct {
    char symbol[QC_MAX_SYMBOL];
    double qty;
    double avg_cost;
    int64_t opened_ts;
} qc_ledger_position_t;

typedef struct {
    double cash;
    double initial_cash;
    qc_ledger_pos_row_t positions[QC_LEDGER_MAX_POSITIONS];
    size_t n_positions;
} qc_ledger_state_t;

typedef struct {
    char ts[32];
    char symbol[QC_MAX_SYMBOL];
    char side[8];
    double qty;
    double price;
    double slippage_bps;
    double commission;
} qc_trade_row_t;

typedef struct {
    sqlite3 *db;
    pthread_mutex_t mutex;
} qc_paper_ledger_t;

/* Opens or creates the database. ":memory:" works for tests. Returns 0 or -1. */
int qc_ledger_open(qc_paper_ledger_t *ledger, const char *db_path);
void qc_ledger_close(qc_paper_ledger_t *ledger);

int qc_ledger_get_state(qc_paper_ledger_t *ledger, qc_ledger_state_t *out);
void qc_ledger_reset(qc_paper_ledger_t *ledger);

/* Applies one fill atomically. out_realized_pnl (optional) receives the P&L
 * realized on the closed part of the position (0 when the fill only opens or
 * adds to a position). Returns 0 on success, -1 on failure. */
int qc_ledger_execute_fill(qc_paper_ledger_t *ledger, const char *symbol, const char *side,
                           double qty, double price, double slip_bps, double commission,
                           double *out_realized_pnl);

/* Open positions (qty != 0) with their open timestamp in ns. */
int qc_ledger_get_open_positions(qc_paper_ledger_t *ledger, qc_ledger_position_t *out,
                                 size_t cap, size_t *n_out);

/* Most recent trades, newest first. */
int qc_ledger_recent_trades(qc_paper_ledger_t *ledger, int limit, qc_trade_row_t *out,
                            size_t cap, size_t *n_out);

int qc_ledger_trade_count(qc_paper_ledger_t *ledger);
int qc_ledger_avg_slippage(qc_paper_ledger_t *ledger, double *out_avg, int *out_count);

#endif /* QUANTCORE_PAPER_LEDGER_H */
