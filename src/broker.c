#include "quantcore/broker.h"
#include "quantcore/slippage.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static double py_round2(double x) {
    if (!isfinite(x)) return x;
    return rint(x * 100.0) / 100.0;
}

static void upper_copy(char *dst, size_t cap, const char *src) {
    if (cap == 0) return;
    size_t i = 0;
    for (; src != NULL && src[i] != '\0' && i + 1 < cap; ++i)
        dst[i] = (char)toupper((unsigned char)src[i]);
    dst[i] = '\0';
}

static int64_t realtime_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (int64_t)ts.tv_sec * 1000000000LL + (int64_t)ts.tv_nsec;
}

/* US Eastern offset in minutes: EST -300, EDT -240 (second Sunday of March
 * through first Sunday of November), at day granularity. */
static int weekday_of(int year, int mon0, int day) {
    struct tm m;
    memset(&m, 0, sizeof(m));
    m.tm_year = year - 1900;
    m.tm_mon = mon0;
    m.tm_mday = day;
    m.tm_isdst = -1;
    const time_t t = timegm(&m);
    struct tm out;
    gmtime_r(&t, &out);
    return out.tm_wday;
}

static int et_offset_minutes(int64_t now_ns) {
    const time_t t = (time_t)(now_ns / 1000000000LL);
    struct tm tm;
    gmtime_r(&t, &tm);
    const int year = tm.tm_year + 1900;
    const int march_first_wday = weekday_of(year, 2, 1);
    const int dst_start_day = 1 + ((7 - march_first_wday) % 7) + 7;
    const int nov_first_wday = weekday_of(year, 10, 1);
    const int dst_end_day = 1 + ((7 - nov_first_wday) % 7);
    static const int mdays[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    const int leap = (year % 4 == 0 && (year % 100 != 0 || year % 400 == 0));
    const int march_doy = 31 + (leap ? 29 : 28) + dst_start_day;
    int nov_doy = 0;
    for (int m = 0; m < 10; ++m) nov_doy += mdays[m];
    if (leap) nov_doy += 1;
    nov_doy += dst_end_day;
    const int doy = tm.tm_yday + 1;
    if (doy > march_doy && doy < nov_doy) return -240;
    return -300;
}

int qc_broker_is_crypto(const char *symbol) {
    return symbol != NULL && strstr(symbol, "-USD") != NULL;
}

static double mock_price(const char *symbol) {
    static const struct {
        const char *sym;
        double price;
    } table[] = {
        {"AAPL", 225.50}, {"MSFT", 420.10}, {"NVDA", 135.80}, {"TSLA", 245.00},
        {"AMD", 165.20}, {"SPY", 555.00}, {"QQQ", 485.00}, {"IWM", 220.00},
        {"GLD", 240.00}, {"TLT", 95.00}, {"BTC-USD", 65000.0}, {"ETH-USD", 3200.0},
        {"SOL-USD", 145.00}, {"AVAX-USD", 35.00}, {"MU", 110.00}, {"SNDK", 45.00},
    };
    for (size_t i = 0; i < sizeof(table) / sizeof(table[0]); ++i) {
        if (strcmp(table[i].sym, symbol) == 0) return table[i].price;
    }
    return 100.0;
}

double qc_broker_local_mark_price(const qc_paper_broker_t *broker, const char *symbol) {
    if (broker == NULL || symbol == NULL || broker->data_dir[0] == '\0') return NAN;
    char sym[QC_MAX_SYMBOL];
    upper_copy(sym, sizeof(sym), symbol);
    char path[640];
    snprintf(path, sizeof(path), "%s/csv/equities/%s.csv", broker->data_dir, sym);
    FILE *f = fopen(path, "rb");
    if (f == NULL) return NAN;
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return NAN;
    }
    long sz = ftell(f);
    if (sz <= 0) {
        fclose(f);
        return NAN;
    }
    const long start = sz > 8192 ? sz - 8192 : 0;
    fseek(f, start, SEEK_SET);
    char buf[8193];
    const size_t rd = fread(buf, 1, 8192, f);
    fclose(f);
    buf[rd] = '\0';
    /* Find the start of the last non-empty line. */
    size_t len = strlen(buf);
    while (len > 0 && (buf[len - 1] == '\n' || buf[len - 1] == '\r' || buf[len - 1] == ' ')) buf[--len] = '\0';
    if (len == 0) return NAN;
    char *line = buf + len;
    while (line > buf && line[-1] != '\n') --line;
    char *fields[7];
    int nf = 0;
    char *p = line;
    fields[nf++] = p;
    while (*p && nf < 7) {
        if (*p == ',') {
            *p = '\0';
            fields[nf++] = p + 1;
        }
        ++p;
    }
    if (nf < 5) return NAN;
    char *end = NULL;
    const double close = strtod(fields[4], &end);
    if (end == fields[4] || !isfinite(close) || close <= 0.0) return NAN;
    return close;
}

int qc_broker_init(qc_paper_broker_t *broker, const char *db_path, const char *data_dir,
                   int session_rules) {
    if (broker == NULL) return -1;
    memset(broker, 0, sizeof(*broker));
    if (db_path == NULL) db_path = ":memory:";
    if (qc_ledger_open(&broker->ledger, db_path) != 0) return -1;
    if (data_dir != NULL) snprintf(broker->data_dir, sizeof(broker->data_dir), "%s", data_dir);
    qc_risk_config_t cfg;
    qc_risk_config_defaults(&cfg);
    /* Values from config/system.yaml (same as the Python defaults). */
    cfg.max_position_pct = 0.05;
    cfg.max_daily_loss_pct = 0.03;
    cfg.max_drawdown_pct = 0.10;
    const int64_t now_ns = realtime_ns();
    cfg.tz_offset_minutes = et_offset_minutes(now_ns);
    if (session_rules && cfg.flat_deadline_ns == 0) {
        cfg.session_start_ns = (int64_t)(9 * 3600 + 30 * 60) * 1000000000LL;
        cfg.session_end_ns = (int64_t)(16 * 3600) * 1000000000LL;
        cfg.flat_deadline_ns = (int64_t)(15 * 3600 + 55 * 60) * 1000000000LL;
    }
    qc_risk_engine_init(&broker->risk, &cfg);
    broker->has_risk = 1;
    return 0;
}

void qc_broker_destroy(qc_paper_broker_t *broker) {
    if (broker == NULL) return;
    if (broker->has_risk) {
        qc_risk_engine_destroy(&broker->risk);
        broker->has_risk = 0;
    }
    qc_ledger_close(&broker->ledger);
}

static void reject(qc_order_result_t *out, const char *reason, const char *detail,
                   const char *symbol, const char *side) {
    snprintf(out->status, sizeof(out->status), "REJECTED");
    snprintf(out->reason, sizeof(out->reason), "%s", reason);
    snprintf(out->detail, sizeof(out->detail), "%s", detail != NULL ? detail : "");
    if (symbol != NULL) snprintf(out->symbol, sizeof(out->symbol), "%s", symbol);
    if (side != NULL) snprintf(out->side, sizeof(out->side), "%s", side);
}

int qc_broker_submit_order(qc_paper_broker_t *broker, const char *symbol, const char *side,
                           double qty, const char *algo, int has_live_price, double live_price,
                           int simulate, qc_order_result_t *out) {
    if (broker == NULL || out == NULL || symbol == NULL || side == NULL || algo == NULL) return -1;
    memset(out, 0, sizeof(*out));
    char sym[QC_MAX_SYMBOL], sd[8], al[8];
    upper_copy(sym, sizeof(sym), symbol);
    upper_copy(sd, sizeof(sd), side);
    upper_copy(al, sizeof(al), algo);
    snprintf(out->symbol, sizeof(out->symbol), "%s", sym);
    snprintf(out->side, sizeof(out->side), "%s", sd);

    if ((strcmp(sd, "BUY") != 0 && strcmp(sd, "SELL") != 0) ||
        (strcmp(al, "MARKET") != 0 && strcmp(al, "VWAP") != 0 && strcmp(al, "TWAP") != 0)) {
        reject(out, "INVALID_ORDER", "", sym, sd);
        return 0;
    }
    if (!isfinite(qty) || qty <= 0.0) {
        reject(out, "INVALID_QUANTITY", "", sym, sd);
        return 0;
    }
    if (has_live_price && live_price <= 0.0) {
        reject(out, "INVALID_PRICE", "", sym, sd);
        return 0;
    }

    /* Resolve the mark price. */
    double price = NAN;
    const char *price_source = NULL;
    char source_buf[24];
    if (has_live_price && live_price > 0.0) {
        price = live_price;
        price_source = "caller_price";
    } else if (simulate) {
        price = mock_price(sym);
        price_source = "simulated";
    } else {
        price = qc_broker_local_mark_price(broker, sym);
        if (isfinite(price)) price_source = "local_cache";
    }
    if (!isfinite(price) || price <= 0.0) {
        char detail[160];
        snprintf(detail, sizeof(detail), "No live price or local cache for %s", sym);
        reject(out, "NO_MARKET_PRICE", detail, sym, sd);
        return 0;
    }
    snprintf(source_buf, sizeof(source_buf), "%s", price_source);
    snprintf(out->price_source, sizeof(out->price_source), "%s", source_buf);

    qc_ledger_state_t state;
    if (qc_ledger_get_state(&broker->ledger, &state) != 0) return -1;
    const int64_t now_ns = realtime_ns();

    qc_ledger_position_t open_positions[QC_LEDGER_MAX_POSITIONS];
    size_t n_open = 0;
    qc_ledger_get_open_positions(&broker->ledger, open_positions, QC_LEDGER_MAX_POSITIONS, &n_open);

    /* Build the portfolio snapshot for the risk gate. */
    qc_position_t risk_positions[QC_LEDGER_MAX_POSITIONS];
    double equity = state.cash;
    double held_qty = 0.0;
    for (size_t i = 0; i < state.n_positions; ++i) {
        const qc_ledger_pos_row_t *p = &state.positions[i];
        qc_position_t *rp = &risk_positions[i];
        memset(rp, 0, sizeof(*rp));
        snprintf(rp->symbol, sizeof(rp->symbol), "%s", p->symbol);
        rp->quantity = p->qty;
        rp->average_cost = p->avg_cost;
        rp->unrealized_pnl = 0.0;
        for (size_t k = 0; k < n_open; ++k) {
            if (strcmp(open_positions[k].symbol, p->symbol) == 0) rp->entry_time_ns = open_positions[k].opened_ts;
        }
        double mark;
        if (strcmp(p->symbol, sym) == 0) {
            mark = price;
            held_qty = p->qty;
        } else {
            const double local = qc_broker_local_mark_price(broker, p->symbol);
            mark = isfinite(local) ? local : p->avg_cost;
        }
        equity += p->qty * mark;
    }
    qc_portfolio_t pf;
    memset(&pf, 0, sizeof(pf));
    pf.timestamp_ns = now_ns;
    pf.total_equity = equity;
    pf.cash = state.cash;
    pf.positions = risk_positions;
    pf.n_positions = state.n_positions;
    qc_risk_engine_update_portfolio(&broker->risk, &pf);

    qc_order_t order;
    memset(&order, 0, sizeof(order));
    snprintf(order.symbol, sizeof(order.symbol), "%s", sym);
    order.side = strcmp(sd, "BUY") == 0 ? QC_SIDE_BUY : QC_SIDE_SELL;
    order.type = QC_ORDER_MARKET;
    order.quantity = qty;
    order.has_limit_price = false;
    const qc_risk_result_t rr = qc_risk_engine_check_order(&broker->risk, &order, &pf, price);
    if (rr.decision != QC_RISK_APPROVE) {
        const int is_halt = rr.decision == QC_RISK_HALT_TRADING;
        snprintf(out->status, sizeof(out->status), "REJECTED");
        snprintf(out->reason, sizeof(out->reason), "%s", is_halt ? "RISK_HALT" : "RISK_REJECT");
        snprintf(out->detail, sizeof(out->detail), "%s", rr.reason);
        snprintf(out->risk_check, sizeof(out->risk_check), "%s", is_halt ? "halted" : "rejected");
        return 0;
    }

    /* Slippage and commission through the unified model. */
    qc_slippage_model_t model;
    qc_slippage_default_model(&model, qc_broker_is_crypto(sym));
    const double slip_bps = qc_slippage_algo_bps(al, qty, &model);
    const double commission = qc_slippage_commission(al, qty);
    const int is_buy = strcmp(sd, "BUY") == 0;
    const double fill_price = qc_slippage_fill_price(price, is_buy, slip_bps);

    if (is_buy && (qty * fill_price + commission) > state.cash) {
        reject(out, "INSUFFICIENT_BUYING_POWER", "", sym, sd);
        return 0;
    }
    if (!is_buy && qty > held_qty) {
        reject(out, "INSUFFICIENT_POSITION", "", sym, sd);
        return 0;
    }

    const int closing = (is_buy && held_qty < 0.0) || (!is_buy && held_qty > 0.0);
    double realized = 0.0;
    if (qc_ledger_execute_fill(&broker->ledger, sym, sd, qty, fill_price, slip_bps, commission,
                               &realized) != 0) {
        reject(out, "LEDGER_WRITE_FAILED", "", sym, sd);
        return 0;
    }
    if (broker->has_risk) {
        if (closing) {
            qc_risk_engine_record_trade_result(&broker->risk, realized > 0.0, sym, now_ns);
        } else {
            qc_risk_engine_record_order_filled(&broker->risk, now_ns);
        }
    }

    snprintf(out->status, sizeof(out->status), "FILLED");
    out->qty = qty;
    out->fill_price = py_round2(fill_price);
    out->slippage_bps = slip_bps;
    out->commission = py_round2(commission);
    out->theoretical_price = py_round2(price);
    snprintf(out->risk_check, sizeof(out->risk_check), "passed");
    return 0;
}
