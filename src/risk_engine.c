#include "quantcore/risk_engine.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#define QC_NS_PER_DAY (86400LL * 1000000000LL)
#define QC_NS_PER_MIN (60LL * 1000000000LL)

void qc_risk_config_defaults(qc_risk_config_t *cfg) {
    if (cfg == NULL) return;
    cfg->max_position_pct = 0.05;
    cfg->max_daily_loss_pct = 0.03;
    cfg->max_drawdown_pct = 0.10;
    cfg->max_intraday_loss_pct = 0.02;
    cfg->max_trades_per_day = 50;
    cfg->max_consecutive_losses = 5;
    cfg->max_position_hold_minutes = 120;
    cfg->session_start_ns = 0;
    cfg->session_end_ns = 0;
    cfg->flat_deadline_ns = 0;
    cfg->tz_offset_minutes = 0;
}

static qc_risk_result_t make_result(qc_risk_decision_t decision, const char *reason) {
    qc_risk_result_t r;
    r.decision = decision;
    snprintf(r.reason, sizeof(r.reason), "%s", reason != NULL ? reason : "");
    return r;
}

static int64_t local_timestamp_ns(const qc_risk_engine_t *engine, int64_t timestamp_ns) {
    return timestamp_ns + (int64_t)engine->config.tz_offset_minutes * QC_NS_PER_MIN;
}

static int64_t local_day(const qc_risk_engine_t *engine, int64_t timestamp_ns) {
    const int64_t local = local_timestamp_ns(engine, timestamp_ns);
    int64_t day = local / QC_NS_PER_DAY;
    if (local < 0 && local % QC_NS_PER_DAY != 0) --day; /* floor division */
    return day;
}

int qc_risk_is_flat_deadline(const qc_risk_engine_t *engine, int64_t timestamp_ns) {
    if (engine->config.flat_deadline_ns == 0) return 0;
    int64_t day_ns = local_timestamp_ns(engine, timestamp_ns) % QC_NS_PER_DAY;
    if (day_ns < 0) day_ns += QC_NS_PER_DAY;
    return day_ns >= engine->config.flat_deadline_ns;
}

int qc_risk_is_outside_session(const qc_risk_engine_t *engine, int64_t timestamp_ns) {
    if (engine->config.session_start_ns == 0 || engine->config.session_end_ns == 0) return 0;
    int64_t day_ns = local_timestamp_ns(engine, timestamp_ns) % QC_NS_PER_DAY;
    if (day_ns < 0) day_ns += QC_NS_PER_DAY;
    return day_ns < engine->config.session_start_ns || day_ns > engine->config.session_end_ns;
}

void qc_risk_engine_init(qc_risk_engine_t *engine, const qc_risk_config_t *cfg) {
    memset(engine, 0, sizeof(*engine));
    if (cfg != NULL) engine->config = *cfg;
    else qc_risk_config_defaults(&engine->config);
    pthread_mutex_init(&engine->mutex, NULL);
    atomic_init(&engine->halted, false);
    engine->last_trade_day_ns = -1;
}

void qc_risk_engine_destroy(qc_risk_engine_t *engine) {
    pthread_mutex_destroy(&engine->mutex);
}

void qc_risk_engine_halt(qc_risk_engine_t *engine, const char *reason) {
    atomic_store(&engine->halted, true);
    fprintf(stderr, "[HALT] %s\n", reason != NULL ? reason : "");
}

bool qc_risk_engine_is_halted(const qc_risk_engine_t *engine) {
    return atomic_load(&engine->halted);
}

void qc_risk_engine_record_trade_result(qc_risk_engine_t *engine, bool was_win,
                                        const char *symbol, int64_t timestamp_ns) {
    (void)symbol;
    pthread_mutex_lock(&engine->mutex);
    const int64_t day = local_day(engine, timestamp_ns);
    if (day != engine->last_trade_day_ns) {
        engine->trades_today = 0;
        engine->consecutive_losses = 0;
        engine->last_trade_day_ns = day;
    }
    engine->trades_today++;
    if (was_win) engine->consecutive_losses = 0;
    else engine->consecutive_losses++;
    if (engine->consecutive_losses >= engine->config.max_consecutive_losses) {
        char reason[QC_RISK_REASON_MAX];
        snprintf(reason, sizeof(reason), "Consecutive losses limit: %d", engine->consecutive_losses);
        qc_risk_engine_halt(engine, reason);
    }
    pthread_mutex_unlock(&engine->mutex);
}

void qc_risk_engine_record_order_filled(qc_risk_engine_t *engine, int64_t timestamp_ns) {
    pthread_mutex_lock(&engine->mutex);
    const int64_t day = local_day(engine, timestamp_ns);
    if (day != engine->last_trade_day_ns) {
        engine->trades_today = 0;
        engine->consecutive_losses = 0;
        engine->last_trade_day_ns = day;
    }
    engine->trades_today++;
    pthread_mutex_unlock(&engine->mutex);
}

void qc_risk_engine_update_portfolio(qc_risk_engine_t *engine, const qc_portfolio_t *snapshot) {
    if (snapshot == NULL) return;
    pthread_mutex_lock(&engine->mutex);
    if (snapshot->total_equity > engine->peak_equity) engine->peak_equity = snapshot->total_equity;

    if (engine->day_start_date_ns == 0 && snapshot->timestamp_ns > 0) {
        engine->day_start_date_ns = snapshot->timestamp_ns;
        engine->session_start_date_ns = snapshot->timestamp_ns;
        if (engine->day_start_equity <= 0) engine->day_start_equity = snapshot->total_equity;
        if (engine->session_start_equity <= 0) engine->session_start_equity = snapshot->total_equity;
    }
    if (engine->peak_equity > 0 &&
        ((engine->peak_equity - snapshot->total_equity) / engine->peak_equity) >=
            engine->config.max_drawdown_pct) {
        qc_risk_engine_halt(engine, "Max drawdown");
    }
    if (snapshot->timestamp_ns > 0) {
        const int64_t day = local_day(engine, snapshot->timestamp_ns);
        if (engine->last_trade_day_ns >= 0 && day != engine->last_trade_day_ns) {
            engine->trades_today = 0;
            engine->consecutive_losses = 0;
            engine->last_trade_day_ns = day;
        }
    }
    pthread_mutex_unlock(&engine->mutex);
}

static qc_risk_result_t check_order_locked(qc_risk_engine_t *engine, const qc_order_t *order,
                                           const qc_portfolio_t *portfolio, double reference_price) {
    if (atomic_load(&engine->halted)) return make_result(QC_RISK_REJECT, "Trading halted");

    /* Session checks: after the flat deadline only risk-reducing orders pass. */
    if (portfolio->timestamp_ns > 0 && qc_risk_is_flat_deadline(engine, portfolio->timestamp_ns)) {
        double held_qty = 0.0;
        for (size_t i = 0; i < portfolio->n_positions; ++i) {
            const qc_position_t *p = &portfolio->positions[i];
            if (strncmp(p->symbol, order->symbol, QC_MAX_SYMBOL) == 0 && p->quantity != 0.0) {
                held_qty = p->quantity;
                break;
            }
        }
        bool is_reducing = false;
        if (held_qty > 0.0 && order->side == QC_SIDE_SELL) {
            is_reducing = order->quantity <= held_qty;
        } else if (held_qty < 0.0 && order->side == QC_SIDE_BUY) {
            is_reducing = order->quantity <= -held_qty;
        }
        if (!is_reducing) {
            return held_qty == 0.0
                       ? make_result(QC_RISK_REJECT,
                                     "Flat deadline: no new positions after 15:55 ET")
                       : make_result(QC_RISK_REJECT,
                                     "Flat deadline: only reducing positions allowed after 15:55 ET");
        }
    }

    /* Overtrading guard. */
    if (engine->trades_today >= engine->config.max_trades_per_day) {
        char reason[QC_RISK_REASON_MAX];
        snprintf(reason, sizeof(reason), "Max trades per day (%d) reached",
                 engine->config.max_trades_per_day);
        return make_result(QC_RISK_REJECT, reason);
    }
    if (engine->consecutive_losses >= engine->config.max_consecutive_losses) {
        return make_result(QC_RISK_HALT_TRADING, "Consecutive losses halt");
    }

    /* Holding time: after the limit, only closing orders on that symbol pass. */
    for (size_t i = 0; i < portfolio->n_positions; ++i) {
        const qc_position_t *pos = &portfolio->positions[i];
        if (pos->quantity != 0.0 && pos->entry_time_ns > 0 && portfolio->timestamp_ns > 0) {
            const int64_t hold_ns = portfolio->timestamp_ns - pos->entry_time_ns;
            const int64_t max_hold_ns =
                (int64_t)engine->config.max_position_hold_minutes * QC_NS_PER_MIN;
            if (hold_ns > max_hold_ns && strncmp(order->symbol, pos->symbol, QC_MAX_SYMBOL) == 0 &&
                ((pos->quantity > 0.0 && order->side == QC_SIDE_BUY) ||
                 (pos->quantity < 0.0 && order->side == QC_SIDE_SELL))) {
                char reason[QC_RISK_REASON_MAX];
                snprintf(reason, sizeof(reason),
                         "Position hold time exceeded %dmin, only closing allowed",
                         engine->config.max_position_hold_minutes);
                return make_result(QC_RISK_REJECT, reason);
            }
        }
    }

    /* Daily equity anchors reset on a new exchange-local day. */
    if (portfolio->timestamp_ns > 0 && engine->day_start_date_ns > 0) {
        const int64_t day_now = local_day(engine, portfolio->timestamp_ns);
        const int64_t day_start = local_day(engine, engine->day_start_date_ns);
        if (day_now != day_start) {
            if (portfolio->total_equity > 0) {
                engine->day_start_equity = portfolio->total_equity;
                engine->session_start_equity = portfolio->total_equity;
            }
            engine->day_start_date_ns = portfolio->timestamp_ns;
            engine->session_start_date_ns = portfolio->timestamp_ns;
        }
    }
    if (engine->day_start_equity <= 0 && portfolio->total_equity > 0) {
        engine->day_start_equity = portfolio->total_equity;
        engine->session_start_equity = portfolio->total_equity;
        engine->day_start_date_ns = portfolio->timestamp_ns;
        engine->session_start_date_ns = portfolio->timestamp_ns;
    }
    if (engine->session_start_equity <= 0 && portfolio->total_equity > 0) {
        engine->session_start_equity = portfolio->total_equity;
    }
    const double daily_loss_pct =
        engine->day_start_equity > 0
            ? (engine->day_start_equity - portfolio->total_equity) / engine->day_start_equity
            : 0.0;
    if (daily_loss_pct >= engine->config.max_daily_loss_pct) {
        qc_risk_engine_halt(engine, "Daily loss limit");
        return make_result(QC_RISK_HALT_TRADING, "Daily loss");
    }
    const double intraday_loss_pct =
        engine->session_start_equity > 0
            ? (engine->session_start_equity - portfolio->total_equity) / engine->session_start_equity
            : 0.0;
    if (intraday_loss_pct >= engine->config.max_intraday_loss_pct) {
        qc_risk_engine_halt(engine, "Intraday loss limit");
        return make_result(QC_RISK_HALT_TRADING, "Intraday loss");
    }

    const double ref_price =
        reference_price > 0.0
            ? reference_price
            : (order->has_limit_price ? order->limit_price : 0.0);
    if (ref_price <= 0.0) {
        return make_result(QC_RISK_REJECT, "Missing market price for risk check");
    }

    /* Post-trade concentration in signed share counts so covering a short
     * reduces exposure instead of adding a new long. */
    double held_qty = 0.0;
    for (size_t i = 0; i < portfolio->n_positions; ++i) {
        const qc_position_t *p = &portfolio->positions[i];
        if (strncmp(p->symbol, order->symbol, QC_MAX_SYMBOL) == 0) {
            held_qty = p->quantity;
            break;
        }
    }
    const double order_qty = (order->side == QC_SIDE_BUY ? 1.0 : -1.0) * order->quantity;
    const double post_trade_qty = held_qty + order_qty;
    const double post_trade_notional = fabs(post_trade_qty * ref_price);
    const double concentration =
        portfolio->total_equity > 0 ? post_trade_notional / portfolio->total_equity : 0.0;
    if (portfolio->total_equity > 0 && concentration > engine->config.max_position_pct) {
        char reason[QC_RISK_REASON_MAX];
        snprintf(reason, sizeof(reason), "Post-trade position %.2f%% exceeds limit %.2f%%",
                 concentration * 100.0, engine->config.max_position_pct * 100.0);
        return make_result(QC_RISK_REJECT, reason);
    }
    return make_result(QC_RISK_APPROVE, "");
}

qc_risk_result_t qc_risk_engine_check_order(qc_risk_engine_t *engine, const qc_order_t *order,
                                            const qc_portfolio_t *portfolio, double reference_price) {
    pthread_mutex_lock(&engine->mutex);
    qc_risk_result_t result = check_order_locked(engine, order, portfolio, reference_price);
    pthread_mutex_unlock(&engine->mutex);
    return result;
}

void qc_risk_engine_reset_day(qc_risk_engine_t *engine, double new_day_start_equity) {
    pthread_mutex_lock(&engine->mutex);
    engine->day_start_equity = new_day_start_equity;
    engine->session_start_equity = new_day_start_equity;
    engine->day_start_date_ns = 0;
    engine->session_start_date_ns = 0;
    engine->trades_today = 0;
    engine->consecutive_losses = 0;
    pthread_mutex_unlock(&engine->mutex);
}

void qc_risk_engine_reset_halt(qc_risk_engine_t *engine) {
    atomic_store(&engine->halted, false);
    pthread_mutex_lock(&engine->mutex);
    engine->consecutive_losses = 0;
    pthread_mutex_unlock(&engine->mutex);
}

int qc_risk_engine_trades_today(qc_risk_engine_t *engine) {
    pthread_mutex_lock(&engine->mutex);
    const int value = engine->trades_today;
    pthread_mutex_unlock(&engine->mutex);
    return value;
}

int qc_risk_engine_consecutive_losses(qc_risk_engine_t *engine) {
    pthread_mutex_lock(&engine->mutex);
    const int value = engine->consecutive_losses;
    pthread_mutex_unlock(&engine->mutex);
    return value;
}
