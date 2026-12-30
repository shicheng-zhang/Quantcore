/* Session-aware risk engine (port of cpp/src/risk_engine.cpp).
 *
 * Thread-safe: every operation takes the engine mutex or an atomic.
 * Timestamps are UTC epoch nanoseconds; tz_offset_minutes converts them to
 * exchange local time (America/New_York EST = -300, EDT = -240).
 */
#ifndef QUANTCORE_RISK_ENGINE_H
#define QUANTCORE_RISK_ENGINE_H

#include "types.h"
#include <pthread.h>
#include <stdatomic.h>

#define QC_RISK_REASON_MAX 160

typedef struct {
    double max_position_pct;
    double max_daily_loss_pct;
    double max_drawdown_pct;
    double max_intraday_loss_pct;
    int max_trades_per_day;
    int max_consecutive_losses;
    int max_position_hold_minutes;
    int64_t session_start_ns;
    int64_t session_end_ns;
    int64_t flat_deadline_ns;
    int tz_offset_minutes;
} qc_risk_config_t;

void qc_risk_config_defaults(qc_risk_config_t *cfg);

typedef enum {
    QC_RISK_APPROVE = 0,
    QC_RISK_REJECT = 1,
    QC_RISK_HALT_TRADING = 2
} qc_risk_decision_t;

typedef struct {
    qc_risk_decision_t decision;
    char reason[QC_RISK_REASON_MAX];
} qc_risk_result_t;

typedef struct {
    pthread_mutex_t mutex;
    qc_risk_config_t config;
    atomic_bool halted;
    double peak_equity;
    double day_start_equity;
    double session_start_equity;
    int64_t day_start_date_ns;
    int64_t session_start_date_ns;
    int trades_today;
    int consecutive_losses;
    int64_t last_trade_day_ns;
} qc_risk_engine_t;

void qc_risk_engine_init(qc_risk_engine_t *engine, const qc_risk_config_t *cfg);
void qc_risk_engine_destroy(qc_risk_engine_t *engine);

qc_risk_result_t qc_risk_engine_check_order(qc_risk_engine_t *engine, const qc_order_t *order,
                                            const qc_portfolio_t *portfolio, double reference_price);
void qc_risk_engine_update_portfolio(qc_risk_engine_t *engine, const qc_portfolio_t *portfolio);
void qc_risk_engine_record_trade_result(qc_risk_engine_t *engine, bool was_win, const char *symbol,
                                        int64_t timestamp_ns);
void qc_risk_engine_record_order_filled(qc_risk_engine_t *engine, int64_t timestamp_ns);
void qc_risk_engine_halt(qc_risk_engine_t *engine, const char *reason);
bool qc_risk_engine_is_halted(const qc_risk_engine_t *engine);
void qc_risk_engine_reset_day(qc_risk_engine_t *engine, double new_day_start_equity);
void qc_risk_engine_reset_halt(qc_risk_engine_t *engine);

int qc_risk_engine_trades_today(qc_risk_engine_t *engine);
int qc_risk_engine_consecutive_losses(qc_risk_engine_t *engine);
int qc_risk_is_flat_deadline(const qc_risk_engine_t *engine, int64_t timestamp_ns);
int qc_risk_is_outside_session(const qc_risk_engine_t *engine, int64_t timestamp_ns);

#endif /* QUANTCORE_RISK_ENGINE_H */
