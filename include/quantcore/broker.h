/* Paper broker (port of python/quantcore/broker/paper_broker.py).
 *
 * Every order goes through the C risk gate, the unified slippage model, and
 * the SQLite paper ledger. Mark price resolution mirrors the Python rules:
 * caller price -> simulated mock (explicit simulate only) -> local CSV cache.
 * A missing price rejects the order (NO_MARKET_PRICE).
 *
 * Fixes while porting:
 *  - Closing fills call qc_risk_engine_record_trade_result with the realized
 *    win/loss, so the consecutive-loss limit is actually enforced. Opening
 *    fills call record_order_filled (one trade count per fill).
 *  - The fill record reports where the mark price came from (price_source).
 */
#ifndef QUANTCORE_BROKER_H
#define QUANTCORE_BROKER_H

#include "paper_ledger.h"
#include "risk_engine.h"
#include <stddef.h>

typedef struct {
    qc_paper_ledger_t ledger;
    qc_risk_engine_t risk;
    int has_risk;
    char data_dir[256];
} qc_paper_broker_t;

typedef struct {
    char status[16]; /* FILLED or REJECTED */
    char reason[40];
    char detail[160];
    char symbol[QC_MAX_SYMBOL];
    char side[8];
    double qty;
    double fill_price;
    double slippage_bps;
    double commission;
    double theoretical_price;
    char price_source[24];
    char risk_check[16];
} qc_order_result_t;

/* data_dir is the root data directory (CSV cache lives under
 * <data_dir>/csv/equities). session_rules enables the 09:30-16:00 ET window
 * and the 15:55 ET flat deadline. Returns 0 or -1. */
int qc_broker_init(qc_paper_broker_t *broker, const char *db_path, const char *data_dir,
                   int session_rules);
void qc_broker_destroy(qc_paper_broker_t *broker);

/* Local cache last close (CSV). Returns NAN when not found. */
double qc_broker_local_mark_price(const qc_paper_broker_t *broker, const char *symbol);

/* Submits an order. Returns 0 when the request was processed (check
 * out->status), -1 on internal error. */
int qc_broker_submit_order(qc_paper_broker_t *broker, const char *symbol, const char *side,
                           double qty, const char *algo, int has_live_price, double live_price,
                           int simulate, qc_order_result_t *out);

/* Returns 1 if the symbol is a crypto pair (contains "-USD"). */
int qc_broker_is_crypto(const char *symbol);

#endif /* QUANTCORE_BROKER_H */
