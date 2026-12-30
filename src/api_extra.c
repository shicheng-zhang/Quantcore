#include "api_common.h"
#include "quantcore/alpha_hunter.h"
#include "quantcore/alt_data.h"
#include "quantcore/backtester.h"
#include "quantcore/black_scholes.h"
#include "quantcore/day_trading.h"
#include "quantcore/exec_algos.h"
#include "quantcore/macro.h"
#include "quantcore/market_data.h"
#include "quantcore/portfolio.h"
#include "quantcore/provider.h"
#include "quantcore/seed_guard.h"
#include "quantcore/time_machine.h"
#include "quantcore/validation.h"
#include "nexus/supervisor.h"

#include <ctype.h>
#include <dirent.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static double pround(double x, double scale) {
    if (!isfinite(x)) return x;
    return rint(x * scale) / scale;
}

static void date_iso(int64_t ts_ns, char out[12]) {
    const time_t t = (time_t)(ts_ns / 1000000000LL);
    struct tm tm;
    gmtime_r(&t, &tm);
    strftime(out, 12, "%Y-%m-%d", &tm);
}

static void data_path(const qc_app_t *app, const char *rel, char *out, size_t cap) {
    snprintf(out, cap, "%s/%s", app->data_dir, rel);
}


/* Current macro regime string from cache, or NULL when unknown/unavailable. */
static const char *current_macro_regime(const qc_app_t *app, char *buf, size_t cap) {
    qc_sb_t macro;
    qc_sb_init(&macro);
    if (qc_macro_get_regime_json(app->data_dir, &macro) != 0) {
        qc_sb_free(&macro);
        return NULL;
    }
    char regime[32] = "";
    const int ok = qc_json_get_string(qc_sb_cstr(&macro), "regime", regime, sizeof(regime));
    qc_sb_free(&macro);
    if (!ok || strcmp(regime, "UNKNOWN") == 0 || regime[0] == '\0') return NULL;
    snprintf(buf, cap, "%s", regime);
    return buf;
}

/* ---------- Execution simulation ---------- */

int h_exec_simulate(void *ctx, const qc_http_request_t *req, qc_http_response_t *res) {
    (void)ctx;
    char sym_raw[64], algo[16];
    double shares_d = 0.0;
    if (req->body == NULL ||
        !qc_json_get_string(req->body, "symbol", sym_raw, sizeof(sym_raw)) ||
        !qc_json_get_double(req->body, "shares", &shares_d) ||
        !qc_json_get_string(req->body, "algo", algo, sizeof(algo))) {
        qc_http_res_error(res, 422, "symbol, shares and algo are required");
        return 0;
    }
    char symbol[QC_MAX_SYMBOL];
    qc_api_upper_symbol(sym_raw, symbol);
    char algo_up[16];
    qc_api_upper_symbol(algo, algo_up);
    if (!qc_api_valid_symbol(symbol) || !isfinite(shares_d) || shares_d <= 0.0 ||
        shares_d > 10000000.0 || rint(shares_d) != shares_d ||
        (strcmp(algo_up, "MARKET") != 0 && strcmp(algo_up, "VWAP") != 0 &&
         strcmp(algo_up, "TWAP") != 0)) {
        qc_http_res_error(res, 422, "Invalid execution request");
        return 0;
    }
    /* Use recent synthetic 5-minute bars (same timeframe as the Python algo). */
    qc_bar_t *bars = calloc(QC_INTRADAY_MAX_BARS, sizeof(qc_bar_t));
    size_t n = 0;
    qc_sb_t sb;
    qc_sb_init(&sb);
    if (bars == NULL || qc_intraday_generate(symbol, "5m", "1d", bars, QC_INTRADAY_MAX_BARS, &n) != 0 || n < 2) {
        free(bars);
        qc_sb_append(&sb, "{\"error\":\"No intraday bars available for execution simulation\"}");
        qc_api_reply(res, 200, &sb);
        return 0;
    }
    const size_t take = n > 40 ? 40 : n;
    const size_t off = n - take;
    double *prices = calloc(take, sizeof(double));
    double *volumes = calloc(take, sizeof(double));
    if (prices == NULL || volumes == NULL) {
        free(bars); free(prices); free(volumes); qc_sb_free(&sb);
        qc_http_res_error(res, 500, "Out of memory");
        return 0;
    }
    for (size_t i = 0; i < take; ++i) {
        prices[i] = bars[off + i].close;
        volumes[i] = bars[off + i].volume;
    }
    free(bars);
    qc_exec_result_t r;
    const int rc = qc_exec_simulate(symbol, (long)shares_d, algo_up, prices, volumes, take, &r);
    free(prices); free(volumes);
    if (rc != 0) {
        qc_sb_append(&sb, "{\"error\":\"Execution simulation failed\"}");
        qc_api_reply(res, 200, &sb);
        return 0;
    }
    qc_sb_append(&sb, "{\"symbol\":");
    qc_sb_append_json_string(&sb, r.symbol);
    qc_sb_append(&sb, ",\"algo\":");
    qc_sb_append_json_string(&sb, r.algo);
    qc_sb_appendf(&sb, ",\"target_shares\":%ld,\"executed_shares\":%ld,\"benchmark_vwap\":",
                  r.target_shares, r.executed_shares);
    qc_sb_append_json_number(&sb, r.benchmark_vwap);
    qc_sb_append(&sb, ",\"avg_execution_price\":");
    qc_sb_append_json_number(&sb, r.avg_execution_price);
    qc_sb_append(&sb, ",\"slippage_bps\":");
    qc_sb_append_json_number(&sb, r.slippage_bps);
    qc_sb_append(&sb, ",\"market_slippage_bps\":");
    qc_sb_append_json_number(&sb, r.market_slippage_bps);
    qc_sb_append(&sb, ",\"savings_vs_market\":");
    qc_sb_append_json_number(&sb, r.savings_vs_market);
    qc_sb_append(&sb,
                 ",\"model_note\":\"Model output only. Almgren-Chriss impact on recent volume; "
                 "not a measured fill. Savings compare this algo with a single-slice market order "
                 "in the same model.\"}");
    qc_api_reply(res, 200, &sb);
    return 0;
}

/* ---------- Nexus engine & ghost exchange ---------- */

static void humanize_age(double seconds, char *out, size_t cap) {
    if (seconds < 1.0) snprintf(out, cap, "now");
    else if (seconds < 60.0) snprintf(out, cap, "%ds", (int)seconds);
    else if (seconds < 3600.0) snprintf(out, cap, "%dm", (int)(seconds / 60.0));
    else if (seconds < 86400.0) snprintf(out, cap, "%.1fh", seconds / 3600.0);
    else snprintf(out, cap, "%.1fd", seconds / 86400.0);
}

int h_nexus_telemetry(void *ctx, const qc_http_request_t *req, qc_http_response_t *res) {
    (void)req;
    qc_app_t *app = ctx;
    char live_path[640], static_path[640], path[640];
    data_path(app, "nexus_live.json", live_path, sizeof(live_path));
    data_path(app, "nexus_telemetry.json", static_path, sizeof(static_path));
    struct stat st_live;
    const char *chosen = NULL;
    if (stat(live_path, &st_live) == 0) chosen = live_path;
    else if (stat(static_path, &st_live) == 0) chosen = static_path;
    if (chosen == NULL) {
        qc_http_res_json(res, 200,
                         "{\"status\":\"IDLE\",\"message\":\"Engine has not been run yet.\","
                         "\"telemetry_state\":\"OFFLINE\",\"telemetry_age_human\":\"never\","
                         "\"engine_running\":false,\"sor_dark_pct\":0.30,"
                         "\"warnings\":[\"no telemetry file on disk\"]}");
        return 0;
    }
    snprintf(path, sizeof(path), "%s", chosen);
    char *raw = NULL;
    if (qc_api_read_capped(path, &raw, 2 * 1024 * 1024) != 0 || raw == NULL) {
        qc_http_res_json(res, 200,
                         "{\"status\":\"DEGRADED\",\"message\":\"Telemetry is being updated; retry shortly.\","
                         "\"telemetry_state\":\"OFFLINE\",\"telemetry_age_human\":\"never\","
                         "\"engine_running\":false,\"sor_dark_pct\":0.30,"
                         "\"warnings\":[\"telemetry read failed\"]}");
        return 0;
    }
    const time_t now = time(NULL);
    const double age = fmax(0.0, (double)(now - st_live.st_mtime));
    double bid = 0, ask = 0, imp = 0, lat = 0, sor = 0.30;
    const int has_bid = qc_json_get_double(raw, "best_bid", &bid);
    const int has_ask = qc_json_get_double(raw, "best_ask", &ask);
    const int has_imp = qc_json_get_double(raw, "dark_improvement", &imp);
    const int has_lat = qc_json_get_double(raw, "latency_ns_mean", &lat);
    qc_json_get_double(raw, "sor_dark_pct", &sor);
    qc_sb_t warnings;
    qc_sb_init(&warnings);
    qc_sb_append(&warnings, "[");
    int nw = 0;
#define ADD_WARN(fmt, ...) do { \
    if (nw++) qc_sb_append(&warnings, ","); \
    char _w[256]; snprintf(_w, sizeof(_w), fmt, __VA_ARGS__); \
    qc_sb_append_json_string(&warnings, _w); } while (0)
    if (has_imp && (imp < 0.5 || imp > 2.0)) {
        char num[32];
        snprintf(num, sizeof(num), "%g", imp);
        if (nw++) qc_sb_append(&warnings, ",");
        char w[256];
        snprintf(w, sizeof(w), "dark_improvement=%sbps is outside the engine range [0.5, 2.0] bps", num);
        qc_sb_append_json_string(&warnings, w);
    }
    if (has_bid && has_ask) {
        if (bid >= ask) {
            char w[256];
            snprintf(w, sizeof(w), "crossed book: best_bid=%g >= best_ask=%g", bid, ask);
            if (nw++) qc_sb_append(&warnings, ",");
            qc_sb_append_json_string(&warnings, w);
        }
        if (bid <= 0 || ask <= 0) {
            char w[256];
            snprintf(w, sizeof(w), "non-positive quote: bid=%g ask=%g", bid, ask);
            if (nw++) qc_sb_append(&warnings, ",");
            qc_sb_append_json_string(&warnings, w);
        }
    }
    if (has_lat && lat != 0.0 && lat < 0.0) {
        char w[128];
        snprintf(w, sizeof(w), "negative latency_ns_mean=%g", lat);
        if (nw++) qc_sb_append(&warnings, ",");
        qc_sb_append_json_string(&warnings, w);
    }
    char age_human[32];
    humanize_age(age, age_human, sizeof(age_human));
    if (age > 60.0) {
        if (nw++) qc_sb_append(&warnings, ",");
        char w[160];
        snprintf(w, sizeof(w), "telemetry is %s old \xE2\x80\x94 engine is not writing", age_human);
        qc_sb_append_json_string(&warnings, w);
    }
#undef ADD_WARN
    qc_sb_append(&warnings, "]");
    const char *state = age <= 5.0 ? "LIVE" : (age <= 60.0 ? "STALE" : "OFFLINE");
    const int running = qc_supervisor_status(app->data_dir, "nexus", NULL);

    /* Append computed fields before the closing brace of the engine payload. */
    size_t len = strlen(raw);
    while (len > 0 && isspace((unsigned char)raw[len - 1])) --len;
    if (len == 0 || raw[len - 1] != '}') {
        free(raw);
        qc_sb_free(&warnings);
        qc_http_res_json(res, 200,
                         "{\"status\":\"ERROR\",\"message\":\"telemetry payload is not an object\","
                         "\"warnings\":[\"malformed telemetry\"]}");
        return 0;
    }
    qc_sb_t sb;
    qc_sb_init(&sb);
    qc_sb_append_n(&sb, raw, len - 1);
    qc_sb_append(&sb, ",\"warnings\":");
    qc_sb_append(&sb, qc_sb_cstr(&warnings));
    qc_sb_append(&sb, ",\"telemetry_age_s\":");
    qc_sb_append_json_number(&sb, pround(age, 10.0));
    qc_sb_append(&sb, ",\"telemetry_age_human\":");
    qc_sb_append_json_string(&sb, age_human);
    qc_sb_append(&sb, ",\"telemetry_state\":");
    qc_sb_append_json_string(&sb, state);
    qc_sb_appendf(&sb, ",\"engine_managed\":%s,\"engine_running\":%s,\"sor_dark_pct\":",
                  running ? "true" : "false", running ? "true" : "false");
    qc_sb_append_json_number(&sb, sor);
    qc_sb_append(&sb, "}");
    free(raw);
    qc_sb_free(&warnings);
    qc_api_reply(res, 200, &sb);
    return 0;
}

int h_nexus_start(void *ctx, const qc_http_request_t *req, qc_http_response_t *res) {
    if (qc_api_control(req, res) != 0) return 0;
    qc_app_t *app = ctx;
    qc_sb_t sb;
    qc_sb_init(&sb);
    if (qc_supervisor_start(app->root, app->data_dir, "nexus") == 0) {
        qc_sb_append(&sb, "{\"status\":\"STARTED\",\"message\":\"Nexus Live Engine engaged.\"}");
    } else {
        qc_sb_append(&sb, "{\"status\":\"ERROR\",\"message\":\"Could not start the Nexus engine.\"}");
    }
    qc_api_reply(res, 200, &sb);
    return 0;
}

static void logs_response(const qc_app_t *app, const char *log_name, int tail_lines,
                          const char *waiting_msg, qc_http_response_t *res) {
    char rel[128], path[640];
    snprintf(rel, sizeof(rel), "runtime/%s", log_name);
    data_path(app, rel, path, sizeof(path));
    char *raw = NULL;
    if (qc_api_read_capped(path, &raw, 2 * 1024 * 1024) != 0 || raw == NULL) {
        qc_sb_t sb;
        qc_sb_init(&sb);
        qc_sb_append(&sb, "{\"logs\":");
        qc_sb_append_json_string(&sb, waiting_msg);
        qc_sb_append(&sb, "}");
        qc_api_reply(res, 200, &sb);
        return;
    }
    /* Collect last tail_lines lines. */
    size_t n_lines = 0;
    for (char *p = raw; *p; ++p) if (*p == '\n') ++n_lines;
    if (raw[0] != '\0' && raw[strlen(raw) - 1] != '\n') ++n_lines;
    size_t skip = n_lines > (size_t)tail_lines ? n_lines - (size_t)tail_lines : 0;
    char *start = raw;
    size_t seen = 0;
    while (*start && seen < skip) {
        if (*start == '\n') ++seen;
        ++start;
    }
    qc_sb_t sb;
    qc_sb_init(&sb);
    qc_sb_append(&sb, "{\"logs\":");
    qc_sb_append_json_string(&sb, start);
    qc_sb_append(&sb, "}");
    free(raw);
    qc_api_reply(res, 200, &sb);
}

int h_nexus_logs(void *ctx, const qc_http_request_t *req, qc_http_response_t *res) {
    (void)req;
    logs_response(ctx, "nexus.log", 30, "Waiting for engine to start...", res);
    return 0;
}

int h_ghost_execute(void *ctx, const qc_http_request_t *req, qc_http_response_t *res) {
    if (qc_api_control(req, res) != 0) return 0;
    qc_app_t *app = ctx;
    double shares = 0.0, vol = 0.0;
    if (req->body == NULL || !qc_json_get_double(req->body, "shares", &shares) ||
        !qc_json_get_double(req->body, "volatility", &vol) || !isfinite(shares) ||
        shares <= 0.0 || shares > 10000000.0 || rint(shares) != shares || !isfinite(vol) ||
        vol <= 0.0 || vol > 5.0) {
        qc_http_res_error(res, 422, "shares and volatility are required (shares 1..10000000, volatility 0..5)");
        return 0;
    }
    char path[640];
    data_path(app, "ghost_trigger.json", path, sizeof(path));
    char payload[256];
    snprintf(payload, sizeof(payload), "{\"shares\": %ld, \"vol\": %.6f}", (long)shares, vol);
    if (qc_api_write_atomic(path, payload) != 0) {
        qc_http_res_error(res, 500, "Could not write ghost trigger");
        return 0;
    }
    qc_http_res_json(res, 200, "{\"status\":\"TRIGGERED\"}");
    return 0;
}

int h_ghost_status(void *ctx, const qc_http_request_t *req, qc_http_response_t *res) {
    (void)req;
    qc_app_t *app = ctx;
    char path[640];
    data_path(app, "nexus_live.json", path, sizeof(path));
    char *raw = NULL;
    if (qc_api_read_capped(path, &raw, 2 * 1024 * 1024) != 0 || raw == NULL) {
        qc_http_res_json(res, 200, "{\"ghost_active\":false}");
        return 0;
    }
    int active = 0;
    double target = 0, filled = 0, theo = 0, actual = 0, slip = 0, queue = 0, partials = 0;
    qc_json_get_bool(raw, "ghost_active", &active);
    qc_json_get_double(raw, "ghost_target", &target);
    qc_json_get_double(raw, "ghost_filled", &filled);
    qc_json_get_double(raw, "ghost_theo", &theo);
    qc_json_get_double(raw, "ghost_actual", &actual);
    qc_json_get_double(raw, "ghost_slippage_usd", &slip);
    qc_json_get_double(raw, "ghost_queue", &queue);
    qc_json_get_double(raw, "ghost_partial_fills", &partials);
    free(raw);
    qc_sb_t sb;
    qc_sb_init(&sb);
    qc_sb_appendf(&sb, "{\"active\":%s,\"target\":%.0f,\"filled\":%.0f,\"theo\":",
                  active ? "true" : "false", target, filled);
    qc_sb_append_json_number(&sb, theo);
    qc_sb_append(&sb, ",\"actual\":");
    qc_sb_append_json_number(&sb, actual);
    qc_sb_append(&sb, ",\"slippage_usd\":");
    qc_sb_append_json_number(&sb, slip);
    qc_sb_appendf(&sb, ",\"queue\":%.0f,\"partials\":%.0f}", queue, partials);
    qc_api_reply(res, 200, &sb);
    return 0;
}

/* ---------- Day trading ---------- */

static int valid_interval(const char *s) {
    static const char *ok[] = {"1m", "5m", "15m", "30m", "1h", "1d", "1wk", "1mo"};
    for (size_t i = 0; i < sizeof(ok) / sizeof(ok[0]); ++i) if (strcmp(s, ok[i]) == 0) return 1;
    return 0;
}

int h_day_analyze(void *ctx, const qc_http_request_t *req, qc_http_response_t *res) {
    qc_app_t *app = ctx;
    const char *raw = qc_http_param(req, 0);
    if (!qc_api_valid_symbol(raw)) {
        qc_http_res_error(res, 422, "Invalid symbol");
        return 0;
    }
    char sym[QC_MAX_SYMBOL], interval[16], period[16];
    qc_api_upper_symbol(raw, sym);
    if (!qc_http_query_get(req, "interval", interval, sizeof(interval))) snprintf(interval, sizeof(interval), "5m");
    if (!qc_http_query_get(req, "period", period, sizeof(period))) snprintf(period, sizeof(period), "5d");
    if (!valid_interval(interval)) {
        qc_http_res_error(res, 422, "Invalid interval");
        return 0;
    }
    char regime[32];
    const char *reg = current_macro_regime(app, regime, sizeof(regime));
    qc_sb_t sb;
    qc_sb_init(&sb);
    if (qc_intraday_analyze_json(sym, interval, period, reg, 1, &sb) != 0) {
        qc_sb_free(&sb);
        qc_http_res_error(res, 500, "Day trading analysis failed");
        return 0;
    }
    qc_api_reply(res, 200, &sb);
    return 0;
}

int h_intraday_backtest(void *ctx, const qc_http_request_t *req, qc_http_response_t *res) {
    (void)ctx;
    const char *raw = qc_http_param(req, 0);
    if (!qc_api_valid_symbol(raw)) {
        qc_http_res_error(res, 422, "Invalid symbol");
        return 0;
    }
    char sym[QC_MAX_SYMBOL], interval[16];
    qc_api_upper_symbol(raw, sym);
    if (!qc_http_query_get(req, "interval", interval, sizeof(interval))) snprintf(interval, sizeof(interval), "5m");
    if (!valid_interval(interval)) {
        qc_http_res_error(res, 422, "Invalid interval");
        return 0;
    }
    qc_sb_t sb;
    qc_sb_init(&sb);
    if (qc_intraday_orb_backtest_json(sym, interval, &sb) != 0) {
        qc_sb_free(&sb);
        qc_http_res_error(res, 500, "Backtest failed");
        return 0;
    }
    qc_api_reply(res, 200, &sb);
    return 0;
}

int h_scalp(void *ctx, const qc_http_request_t *req, qc_http_response_t *res) {
    if (qc_api_control(req, res) != 0) return 0;
    qc_app_t *app = ctx;
    if (!app->broker_ok) {
        qc_api_degraded(res, "Paper broker", NULL,
                        "\"status\":\"REJECTED\",\"reason\":\"Broker unavailable\"");
        return 0;
    }
    char symbol[64], side[16], algo[16], err[160];
    double qty = 0.0;
    if (qc_api_parse_order(req->body, symbol, side, &qty, algo, err, sizeof(err)) != 0) {
        qc_http_res_error(res, 422, err);
        return 0;
    }
    qc_order_result_t r;
    if (qc_broker_submit_order(&app->broker, symbol, side, qty, "VWAP", 0, 0.0, 0, &r) != 0) {
        qc_http_res_error(res, 500, "Order processing failed");
        return 0;
    }
    qc_sb_t sb;
    qc_sb_init(&sb);
    qc_sb_append(&sb, "{\"status\":");
    qc_sb_append_json_string(&sb, r.status);
    qc_sb_append(&sb, ",\"symbol\":");
    qc_sb_append_json_string(&sb, r.symbol);
    qc_sb_append(&sb, ",\"side\":");
    qc_sb_append_json_string(&sb, r.side);
    qc_sb_append(&sb, ",\"qty\":");
    qc_sb_append_json_number(&sb, r.qty);
    if (strcmp(r.status, "FILLED") == 0) {
        qc_sb_append(&sb, ",\"fill_price\":");
        qc_sb_append_json_number(&sb, r.fill_price);
        qc_sb_append(&sb, ",\"slippage_bps\":");
        qc_sb_append_json_number(&sb, r.slippage_bps);
        qc_sb_append(&sb, ",\"commission\":");
        qc_sb_append_json_number(&sb, r.commission);
        qc_sb_append(&sb, ",\"theoretical_price\":");
        qc_sb_append_json_number(&sb, r.theoretical_price);
        qc_sb_append(&sb, ",\"price_source\":");
        qc_sb_append_json_string(&sb, r.price_source);
        qc_sb_append(&sb, ",\"risk_check\":");
        qc_sb_append_json_string(&sb, r.risk_check);
    } else {
        qc_sb_append(&sb, ",\"reason\":");
        qc_sb_append_json_string(&sb, r.reason);
        qc_sb_append(&sb, ",\"detail\":");
        qc_sb_append_json_string(&sb, r.detail);
    }
    qc_sb_append(&sb, "}");
    qc_api_reply(res, 200, &sb);
    return 0;
}

int h_day_alerts(void *ctx, const qc_http_request_t *req, qc_http_response_t *res) {
    (void)req;
    qc_app_t *app = ctx;
    char syms[64][QC_MAX_SYMBOL];
    int n = qc_api_symbols(app, syms, 64);
    if (n > 15) n = 15;
    char csv[512] = "";
    for (int i = 0; i < n; ++i) {
        if (i) strncat(csv, ",", sizeof(csv) - strlen(csv) - 1);
        strncat(csv, syms[i], sizeof(csv) - strlen(csv) - 1);
    }
    char regime[32];
    const char *reg = current_macro_regime(app, regime, sizeof(regime));
    qc_sb_t sb;
    qc_sb_init(&sb);
    if (qc_tactical_scan_json(csv, reg, &sb) != 0) {
        qc_sb_free(&sb);
        qc_http_res_error(res, 500, "Tactical scan failed");
        return 0;
    }
    qc_api_reply(res, 200, &sb);
    return 0;
}

int h_rl_train(void *ctx, const qc_http_request_t *req, qc_http_response_t *res) {
    (void)ctx;
    if (qc_api_control(req, res) != 0) return 0;
    qc_http_res_json(res, 200,
                     "{\"status\":\"NOT_REQUIRED\",\"message\":\"The C server uses a built-in "
                     "heuristic RL policy; there is no offline training step.\"}");
    return 0;
}

/* ---------- Hive-Mind / StatArb / Time Machine / Macro / Alt data ---------- */

int h_hivemind_start(void *ctx, const qc_http_request_t *req, qc_http_response_t *res) {
    if (qc_api_control(req, res) != 0) return 0;
    qc_app_t *app = ctx;
    qc_sb_t sb;
    qc_sb_init(&sb);
    if (qc_supervisor_start(app->root, app->data_dir, "hivemind") == 0) {
        qc_sb_append(&sb, "{\"status\":\"STARTED\",\"message\":\"Hive-Mind daemon started.\"}");
    } else {
        qc_sb_append(&sb, "{\"status\":\"ERROR\",\"message\":\"Could not start the Hive-Mind daemon.\"}");
    }
    qc_api_reply(res, 200, &sb);
    return 0;
}

int h_hivemind_status(void *ctx, const qc_http_request_t *req, qc_http_response_t *res) {
    (void)req;
    qc_app_t *app = ctx;
    char path[640];
    data_path(app, "hivemind_ui.json", path, sizeof(path));
    qc_api_read_json_or(path, "{\"active\":false}", res);
    return 0;
}

int h_hivemind_logs(void *ctx, const qc_http_request_t *req, qc_http_response_t *res) {
    (void)req;
    logs_response(ctx, "hivemind.log", 20, "Waiting for daemon...", res);
    return 0;
}

int h_statarb_status(void *ctx, const qc_http_request_t *req, qc_http_response_t *res) {
    (void)req;
    qc_app_t *app = ctx;
    char path[640];
    data_path(app, "stat_arb_ui.json", path, sizeof(path));
    qc_api_read_json_or(path, "{\"active\":false,\"top_pairs\":[],\"active_pair\":null}", res);
    return 0;
}

int h_tm_run(void *ctx, const qc_http_request_t *req, qc_http_response_t *res) {
    if (qc_api_control(req, res) != 0) return 0;
    qc_app_t *app = ctx;
    char scenario[64] = "2022_crypto_winter";
    if (req->body != NULL) {
        char tmp[64];
        if (qc_json_get_string(req->body, "scenario", tmp, sizeof(tmp))) snprintf(scenario, sizeof(scenario), "%s", tmp);
    }
    qc_sb_t sb;
    qc_sb_init(&sb);
    if (qc_time_machine_run_json(app->data_dir, scenario, &sb) != 0) {
        qc_sb_free(&sb);
        qc_http_res_error(res, 500, "Time machine failed");
        return 0;
    }
    qc_api_reply(res, 200, &sb);
    return 0;
}

int h_tm_report(void *ctx, const qc_http_request_t *req, qc_http_response_t *res) {
    (void)req;
    qc_app_t *app = ctx;
    qc_sb_t sb;
    qc_sb_init(&sb);
    if (qc_time_machine_report_json(app->data_dir, &sb) != 0) {
        qc_sb_free(&sb);
        qc_http_res_error(res, 500, "Report read failed");
        return 0;
    }
    qc_api_reply(res, 200, &sb);
    return 0;
}

int h_macro_state(void *ctx, const qc_http_request_t *req, qc_http_response_t *res) {
    (void)req;
    qc_app_t *app = ctx;
    qc_sb_t sb;
    qc_sb_init(&sb);
    if (qc_macro_get_regime_json(app->data_dir, &sb) != 0) {
        qc_sb_free(&sb);
        qc_http_res_error(res, 500, "Macro engine failed");
        return 0;
    }
    qc_api_reply(res, 200, &sb);
    return 0;
}

int h_alt_feed(void *ctx, const qc_http_request_t *req, qc_http_response_t *res) {
    (void)req;
    qc_app_t *app = ctx;
    qc_sb_t sb;
    qc_sb_init(&sb);
    if (qc_satellite_feed_json(app->data_dir, &sb) != 0) {
        qc_sb_free(&sb);
        qc_http_res_error(res, 500, "Feed read failed");
        return 0;
    }
    qc_api_reply(res, 200, &sb);
    return 0;
}

/* ---------- Volatility desk ---------- */

static uint64_t vrng_next(uint64_t *s) {
    uint64_t x = *s;
    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    *s = x;
    return x * 2685821657736338717ULL;
}

static double vrng_normal(uint64_t *s) {
    double u1 = (double)(vrng_next(s) >> 11) * (1.0 / 9007199254740992.0);
    double u2 = (double)(vrng_next(s) >> 11) * (1.0 / 9007199254740992.0);
    if (u1 < 1e-12) u1 = 1e-12;
    return sqrt(-2.0 * log(u1)) * cos(6.283185307179586 * u2);
}

int h_vol_surface(void *ctx, const qc_http_request_t *req, qc_http_response_t *res) {
    (void)ctx;
    const double spot = qc_http_query_double(req, "spot", 65000.0, 1e-9, 1e9);
    const double iv = qc_http_query_double(req, "iv", 0.45, 1e-9, 10.0);
    static const int days[5] = {7, 14, 30, 60, 90};
    double strikes[15];
    for (int i = 0; i < 15; ++i) strikes[i] = spot * 0.8 + (spot * 0.4) * (double)i / 14.0;
    uint64_t rng = 42;
    qc_sb_t sb;
    qc_sb_init(&sb);
    qc_sb_append(&sb, "{\"strikes\":[");
    for (int i = 0; i < 15; ++i) { if (i) qc_sb_append(&sb, ","); qc_sb_append_json_number(&sb, pround(strikes[i], 100.0)); }
    qc_sb_append(&sb, "],\"expirations_days\":[7,14,30,60,90],\"iv_matrix\":[");
    for (int e = 0; e < 5; ++e) {
        if (e) qc_sb_append(&sb, ",");
        qc_sb_append(&sb, "[");
        const double T = (double)days[e] / 365.0;
        for (int k = 0; k < 15; ++k) {
            const double m = log(spot / strikes[k]);
            const double skew = 0.05 * m + 0.1 * m * m;
            const double term = 0.02 * (1.0 / (T * 365.0));
            double v = iv + skew + term + vrng_normal(&rng) * 0.01;
            if (v < 0.05) v = 0.05;
            if (k) qc_sb_append(&sb, ",");
            qc_sb_append_json_number(&sb, pround(v, 10000.0));
        }
        qc_sb_append(&sb, "]");
    }
    qc_sb_append(&sb, "],\"model_note\":\"Synthetic smile (uncalibrated). Replace with SVI/SSVI for live trading.\"}");
    qc_api_reply(res, 200, &sb);
    return 0;
}

int h_vol_chain(void *ctx, const qc_http_request_t *req, qc_http_response_t *res) {
    (void)ctx;
    const double spot = qc_http_query_double(req, "spot", 65000.0, 1e-9, 1e9);
    const double iv = qc_http_query_double(req, "iv", 0.45, 1e-9, 10.0);
    const long t_days = qc_http_query_long(req, "T_days", 30, 1, 3650);
    const double T = (double)t_days / 365.0;
    const double r = 0.05;
    qc_sb_t sb;
    qc_sb_init(&sb);
    qc_sb_append(&sb, "{\"spot\":");
    qc_sb_append_json_number(&sb, spot);
    qc_sb_appendf(&sb, ",\"T_days\":%ld,\"chain\":[", t_days);
    for (int i = 0; i < 9; ++i) {
        const double K = spot * 0.9 + (spot * 0.2) * (double)i / 8.0;
        double cp = 0, pp = 0;
        qc_bs_greeks_t cg, pg;
        qc_bs_price(spot, K, T, r, iv, QC_OPT_CALL, &cp);
        qc_bs_price(spot, K, T, r, iv, QC_OPT_PUT, &pp);
        qc_bs_greeks(spot, K, T, r, iv, QC_OPT_CALL, QC_THETA_CALENDAR, &cg);
        qc_bs_greeks(spot, K, T, r, iv, QC_OPT_PUT, QC_THETA_CALENDAR, &pg);
        if (i) qc_sb_append(&sb, ",");
        qc_sb_append(&sb, "{\"strike\":");
        qc_sb_append_json_number(&sb, pround(K, 100.0));
        qc_sb_append(&sb, ",\"moneyness\":");
        qc_sb_append_json_number(&sb, pround(K / spot, 1000.0));
        qc_sb_append(&sb, ",\"call_price\":");
        qc_sb_append_json_number(&sb, pround(cp, 100.0));
        qc_sb_append(&sb, ",\"call_delta\":");
        qc_sb_append_json_number(&sb, pround(cg.delta, 1000.0));
        qc_sb_append(&sb, ",\"call_theta\":");
        qc_sb_append_json_number(&sb, pround(cg.theta, 100.0));
        qc_sb_append(&sb, ",\"put_price\":");
        qc_sb_append_json_number(&sb, pround(pp, 100.0));
        qc_sb_append(&sb, ",\"put_delta\":");
        qc_sb_append_json_number(&sb, pround(pg.delta, 1000.0));
        qc_sb_append(&sb, ",\"put_theta\":");
        qc_sb_append_json_number(&sb, pround(pg.theta, 100.0));
        qc_sb_append(&sb, "}");
    }
    qc_sb_append(&sb, "]}");
    qc_api_reply(res, 200, &sb);
    return 0;
}

/* ---------- MLOps / Gauntlet / Seed guard ---------- */

int h_mlops_health(void *ctx, const qc_http_request_t *req, qc_http_response_t *res) {
    (void)ctx; (void)req;
    qc_sb_t sb;
    qc_sb_init(&sb);
    qc_decay_health_json(&sb);
    qc_api_reply(res, 200, &sb);
    return 0;
}

int h_gauntlet(void *ctx, const qc_http_request_t *req, qc_http_response_t *res) {
    if (qc_api_control(req, res) != 0) return 0;
    qc_app_t *app = ctx;
    char strategy[128], uni_buf[16 * 32];
    double observed_sr = 0.0, trials_d = 0.0;
    if (req->body == NULL ||
        !qc_json_get_string(req->body, "strategy_name", strategy, sizeof(strategy)) ||
        !qc_json_get_double(req->body, "observed_sr", &observed_sr) ||
        !qc_json_get_double(req->body, "num_trials", &trials_d) ||
        !isfinite(observed_sr) || observed_sr < -20.0 || observed_sr > 20.0 ||
        !isfinite(trials_d) || trials_d < 1.0 || trials_d > 1000000.0 || rint(trials_d) != trials_d) {
        qc_http_res_error(res, 422, "strategy_name, observed_sr and num_trials are required");
        return 0;
    }
    uni_buf[0] = '\0';
    char items[16][32];
    const int n_items = qc_json_get_string_array(req->body, "universe", (char *)items, 32, 16);
    for (int i = 0; i < n_items; ++i) {
        if (i) strncat(uni_buf, ",", sizeof(uni_buf) - strlen(uni_buf) - 1);
        strncat(uni_buf, items[i], sizeof(uni_buf) - strlen(uni_buf) - 1);
    }
    qc_gauntlet_result_t result;
    if (qc_gauntlet_evaluate(app->data_dir, strategy, observed_sr, (int)trials_d,
                             n_items > 0 ? uni_buf : NULL, &result) != 0) {
        qc_http_res_error(res, 500, "Gauntlet evaluation failed");
        return 0;
    }
    qc_sb_t sb;
    qc_sb_init(&sb);
    qc_gauntlet_result_json(&result, &sb);
    qc_api_reply(res, 200, &sb);
    return 0;
}

static double oldest_csv_age_days(const qc_app_t *app) {
    char dir_path[640];
    data_path(app, "csv/equities", dir_path, sizeof(dir_path));
    DIR *d = opendir(dir_path);
    if (d == NULL) return 999.0;
    const time_t now = time(NULL);
    double oldest = -1.0;
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        const size_t len = strlen(ent->d_name);
        if (len < 5 || strcmp(ent->d_name + len - 4, ".csv") != 0) continue;
        char path[1024];
        snprintf(path, sizeof(path), "%s/%s", dir_path, ent->d_name);
        struct stat st;
        if (stat(path, &st) != 0) continue;
        const double age = (double)(now - st.st_mtime) / 86400.0;
        if (oldest < 0.0 || age > oldest) oldest = age;
    }
    closedir(d);
    return oldest < 0.0 ? 999.0 : oldest;
}

static void seed_paths(const qc_app_t *app, char *meta, size_t meta_cap, char *csv_dir,
                       size_t csv_cap) {
    data_path(app, ".seed_meta.json", meta, meta_cap);
    data_path(app, "csv/equities", csv_dir, csv_cap);
}

int h_seed_force(void *ctx, const qc_http_request_t *req, qc_http_response_t *res) {
    if (qc_api_control(req, res) != 0) return 0;
    qc_app_t *app = ctx;
    char meta_path[640], csv_dir[640];
    seed_paths(app, meta_path, sizeof(meta_path), csv_dir, sizeof(csv_dir));
    qc_seed_status_t st;
    if (qc_seed_check(meta_path, csv_dir, 1, &st) != 0) {
        qc_http_res_error(res, 500, "Seed guard failed");
        return 0;
    }
    qc_sb_t sb;
    qc_sb_init(&sb);
    char iso[40];
    qc_api_iso_now(iso, sizeof(iso));
    qc_sb_appendf(&sb, "{\"boot_count\":%d,\"data_age_days\":", st.boot_count);
    qc_sb_append_json_number(&sb, pround(st.data_age_days, 10.0));
    qc_sb_appendf(&sb, ",\"needs_reseed\":%s,\"reasons\":[", st.needs_reseed ? "true" : "false");
    /* Split comma-separated reasons. */
    {
        char copy[QC_SEED_REASONS_MAX];
        snprintf(copy, sizeof(copy), "%s", st.reasons);
        char *save = NULL;
        int first = 1;
        for (char *tok = strtok_r(copy, ",", &save); tok != NULL; tok = strtok_r(NULL, ",", &save)) {
            while (*tok == ' ') ++tok;
            if (*tok == '\0') continue;
            if (!first) qc_sb_append(&sb, ",");
            first = 0;
            qc_sb_append_json_string(&sb, tok);
        }
    }
    qc_sb_append(&sb, "],\"timestamp\":");
    qc_sb_append_json_string(&sb, iso);
    qc_sb_appendf(&sb, ",\"reseeded_symbols\":%d,\"offline\":true}", st.reseeded_symbols);
    qc_api_reply(res, 200, &sb);
    return 0;
}

int h_seed_status(void *ctx, const qc_http_request_t *req, qc_http_response_t *res) {
    (void)req;
    qc_app_t *app = ctx;
    char meta_path[640], csv_dir[640];
    seed_paths(app, meta_path, sizeof(meta_path), csv_dir, sizeof(csv_dir));
    char *raw = NULL;
    int boot_count = 0, reseed_count = 0, refresh_symbols = 0;
    char last_seed[64] = "never", last_refresh[64] = "never";
    if (qc_api_read_capped(meta_path, &raw, 256 * 1024) == 0 && raw != NULL) {
        long v = 0;
        if (qc_json_get_int(raw, "boot_count", &v)) boot_count = (int)v;
        if (qc_json_get_int(raw, "reseed_count", &v)) reseed_count = (int)v;
        if (qc_json_get_int(raw, "last_refresh_symbols", &v)) refresh_symbols = (int)v;
        char tmp[64];
        if (qc_json_get_string(raw, "last_seed", tmp, sizeof(tmp)) && tmp[0] != '\0')
            snprintf(last_seed, sizeof(last_seed), "%s", tmp);
        if (qc_json_get_string(raw, "last_refresh", tmp, sizeof(tmp)) && tmp[0] != '\0')
            snprintf(last_refresh, sizeof(last_refresh), "%s", tmp);
        free(raw);
    }
    qc_sb_t sb;
    qc_sb_init(&sb);
    qc_sb_appendf(&sb, "{\"boot_count\":%d,\"last_seed\":", boot_count);
    qc_sb_append_json_string(&sb, last_seed);
    qc_sb_append(&sb, ",\"last_refresh\":");
    qc_sb_append_json_string(&sb, last_refresh);
    qc_sb_appendf(&sb, ",\"last_refresh_symbols\":%d,\"reseed_count\":%d,\"data_age_days\":",
                  refresh_symbols, reseed_count);
    qc_sb_append_json_number(&sb, pround(oldest_csv_age_days(app), 10.0));
    qc_sb_append(&sb, ",\"max_age_days\":7,\"max_boots\":50}");
    qc_api_reply(res, 200, &sb);
    return 0;
}

/* ---------- Research ---------- */

int h_hrp(void *ctx, const qc_http_request_t *req, qc_http_response_t *res) {
    (void)req;
    qc_app_t *app = ctx;
    char syms[64][QC_MAX_SYMBOL];
    int n = qc_api_symbols(app, syms, 64);
    if (n < 2) {
        qc_http_res_json(res, 200, "{\"error\":\"Need 2+ symbols\"}");
        return 0;
    }
    if (n > 10) n = 10;
    char csv[512] = "";
    for (int i = 0; i < n; ++i) {
        if (i) strncat(csv, ",", sizeof(csv) - strlen(csv) - 1);
        strncat(csv, syms[i], sizeof(csv) - strlen(csv) - 1);
    }
    qc_price_matrix_t mat;
    if (qc_load_aligned_closes(app->data_dir, csv, &mat) != 0) {
        qc_http_res_error(res, 500, "Out of memory");
        return 0;
    }
    if (mat.n_symbols < 2 || mat.n_days < 3) {
        qc_price_matrix_free(&mat);
        qc_api_degraded(res, "Analytics", "Data unavailable: providers failed and no local cache exists", NULL);
        return 0;
    }
    qc_hrp_result_t hrp;
    if (qc_hrp_optimize(mat.prices, mat.n_days, mat.n_symbols, &hrp) != 0) {
        qc_price_matrix_free(&mat);
        qc_http_res_json(res, 200, "{\"error\":\"Need at least 2 assets with valid data for HRP\"}");
        return 0;
    }
    qc_sb_t sb;
    qc_sb_init(&sb);
    qc_sb_append(&sb, "{\"weights\":{");
    for (size_t i = 0; i < mat.n_symbols; ++i) {
        if (i) qc_sb_append(&sb, ",");
        qc_sb_append_json_string(&sb, mat.symbols[i]);
        qc_sb_append(&sb, ":");
        qc_sb_append_json_number(&sb, hrp.weights[i]);
    }
    qc_sb_append(&sb, "},\"clusters\":[");
    for (size_t i = 0; i < mat.n_symbols; ++i) {
        if (i) qc_sb_append(&sb, ",");
        qc_sb_appendf(&sb, "%d", hrp.clusters[i]);
    }
    qc_sb_append(&sb, "],\"symbols\":[");
    for (size_t i = 0; i < mat.n_symbols; ++i) {
        if (i) qc_sb_append(&sb, ",");
        qc_sb_append_json_string(&sb, mat.symbols[i]);
    }
    qc_sb_append(&sb, "]}");
    qc_price_matrix_free(&mat);
    qc_api_reply(res, 200, &sb);
    return 0;
}

int h_validation(void *ctx, const qc_http_request_t *req, qc_http_response_t *res) {
    (void)ctx; (void)req;
    qc_dsr_result_t r;
    if (qc_deflated_sharpe_ratio(1.5, 50, -0.5, 4.0, 252, -1, &r) != 0) {
        qc_http_res_json(res, 200, "{\"error\":\"Validation failed\"}");
        return 0;
    }
    qc_sb_t sb;
    qc_sb_init(&sb);
    qc_sb_append(&sb, "{\"observed_sr\":");
    qc_sb_append_json_number(&sb, r.observed_sr);
    qc_sb_append(&sb, ",\"expected_max_sr_noise\":");
    qc_sb_append_json_number(&sb, r.expected_max_sr_noise);
    qc_sb_append(&sb, ",\"dsr_probability\":");
    qc_sb_append_json_number(&sb, r.dsr_probability);
    qc_sb_appendf(&sb, ",\"is_significant\":%s,\"trials_penalized\":%d,\"variance_denominator_T\":%d,"
                  "\"legacy_fallback\":%s}",
                  r.is_significant ? "true" : "false", r.trials_penalized,
                  r.variance_denominator_T, r.legacy_fallback ? "true" : "false");
    qc_api_reply(res, 200, &sb);
    return 0;
}

int h_backtest(void *ctx, const qc_http_request_t *req, qc_http_response_t *res) {
    qc_app_t *app = ctx;
    char items[16][32];
    const int n_items = req->body != NULL
                            ? qc_json_get_string_array(req->body, "universe", (char *)items, 32, 16)
                            : 0;
    double slippage = 0.0, lookback_d = 0.0;
    if (n_items < 1 || req->body == NULL ||
        !qc_json_get_double(req->body, "slippage_bps", &slippage) ||
        !qc_json_get_double(req->body, "lookback", &lookback_d) || !isfinite(slippage) ||
        slippage < 0.0 || slippage > 1000.0 || !isfinite(lookback_d) || lookback_d < 2.0 ||
        lookback_d > 2000.0 || rint(lookback_d) != lookback_d) {
        qc_http_res_error(res, 422, "universe, slippage_bps and lookback are required");
        return 0;
    }
    char csv[512] = "";
    for (int i = 0; i < n_items; ++i) {
        if (i) strncat(csv, ",", sizeof(csv) - strlen(csv) - 1);
        strncat(csv, items[i], sizeof(csv) - strlen(csv) - 1);
    }
    qc_price_matrix_t mat;
    if (qc_load_aligned_closes(app->data_dir, csv, &mat) != 0) {
        qc_http_res_error(res, 500, "Out of memory");
        return 0;
    }
    qc_sb_t sb;
    qc_sb_init(&sb);
    if (mat.n_symbols < 2) {
        qc_price_matrix_free(&mat);
        qc_sb_append(&sb, "{\"error\":\"Need at least 2 valid assets in universe to run cross-sectional backtest.\"}");
        qc_api_reply(res, 200, &sb);
        return 0;
    }
    double *equity = calloc(mat.n_days, sizeof(double));
    double *drawdown = calloc(mat.n_days, sizeof(double));
    qc_backtest_metrics_t m;
    const int rc = equity != NULL && drawdown != NULL
                       ? qc_backtest_cross_sectional_momentum(mat.prices, mat.n_days, mat.n_symbols,
                                                              (int)lookback_d, slippage, equity,
                                                              drawdown, &m)
                       : -1;
    if (rc != 0) {
        free(equity); free(drawdown);
        qc_price_matrix_free(&mat);
        char msg[128];
        snprintf(msg, sizeof(msg),
                 "{\"error\":\"Not enough aligned price history for lookback %d\"}", (int)lookback_d);
        qc_sb_append(&sb, msg);
        qc_api_reply(res, 200, &sb);
        return 0;
    }
    qc_sb_append(&sb, "{\"dates\":[");
    char d[12];
    for (size_t i = 0; i < mat.n_days; ++i) {
        if (i) qc_sb_append(&sb, ",");
        date_iso(mat.dates_ns[i], d);
        qc_sb_append_json_string(&sb, d);
    }
    qc_sb_append(&sb, "],\"equity\":[");
    for (size_t i = 0; i < mat.n_days; ++i) { if (i) qc_sb_append(&sb, ","); qc_sb_append_json_number(&sb, equity[i]); }
    qc_sb_append(&sb, "],\"drawdown\":[");
    for (size_t i = 0; i < mat.n_days; ++i) { if (i) qc_sb_append(&sb, ","); qc_sb_append_json_number(&sb, drawdown[i]); }
    qc_sb_append(&sb, "],\"metrics\":{\"total_return\":");
    qc_sb_append_json_number(&sb, pround(m.total_return * 100.0, 100.0));
    qc_sb_append(&sb, ",\"cagr\":");
    qc_sb_append_json_number(&sb, pround(m.cagr * 100.0, 100.0));
    qc_sb_append(&sb, ",\"sharpe\":");
    qc_sb_append_json_number(&sb, pround(m.sharpe, 100.0));
    qc_sb_append(&sb, ",\"max_dd\":");
    qc_sb_append_json_number(&sb, pround(m.max_dd * 100.0, 100.0));
    qc_sb_append(&sb, ",\"avg_daily_turnover\":");
    qc_sb_append_json_number(&sb, pround(m.avg_daily_turnover * 100.0, 100.0));
    qc_sb_append(&sb, "},\"universe\":[");
    for (size_t i = 0; i < mat.n_symbols; ++i) {
        if (i) qc_sb_append(&sb, ",");
        qc_sb_append_json_string(&sb, mat.symbols[i]);
    }
    qc_sb_append(&sb, "]}");
    free(equity); free(drawdown);
    qc_price_matrix_free(&mat);
    qc_api_reply(res, 200, &sb);
    return 0;
}

int h_alpha_scan(void *ctx, const qc_http_request_t *req, qc_http_response_t *res) {
    (void)req;
    qc_app_t *app = ctx;
    char syms[64][QC_MAX_SYMBOL];
    int n = qc_api_symbols(app, syms, 64);
    if (n > 10) n = 10;
    char csv[512] = "";
    for (int i = 0; i < n; ++i) {
        if (i) strncat(csv, ",", sizeof(csv) - strlen(csv) - 1);
        strncat(csv, syms[i], sizeof(csv) - strlen(csv) - 1);
    }
    qc_price_matrix_t mat;
    memset(&mat, 0, sizeof(mat));
    const int load_rc = n >= 2 ? qc_load_aligned_closes(app->data_dir, csv, &mat) : -1;
    if (load_rc != 0 || mat.n_symbols < 2 || mat.n_days < 50) {
        if (load_rc == 0) qc_price_matrix_free(&mat);
        qc_http_res_error(res, 500, "Failed to fetch sufficient universe data from yfinance.");
        return 0;
    }
    const size_t cap = mat.n_symbols * (mat.n_symbols - 1);
    qc_lead_lag_t *ll = calloc(cap, sizeof(qc_lead_lag_t));
    if (ll == NULL) {
        qc_price_matrix_free(&mat);
        qc_http_res_error(res, 500, "Out of memory");
        return 0;
    }
    const size_t found = qc_lead_lag_matrix(mat.prices, mat.n_days, mat.n_symbols, 24, ll, cap);
    qc_sb_t signals;
    qc_sb_init(&signals);
    qc_sb_append(&signals, "[");
    for (size_t i = 0; i < found; ++i) {
        if (i) qc_sb_append(&signals, ",");
        qc_sb_append(&signals, "{\"source\":");
        qc_sb_append_json_string(&signals, mat.symbols[ll[i].source]);
        qc_sb_append(&signals, ",\"target\":");
        qc_sb_append_json_string(&signals, mat.symbols[ll[i].target]);
        qc_sb_appendf(&signals, ",\"lag_hours\":%d,\"correlation\":", ll[i].lag_hours);
        qc_sb_append_json_number(&signals, ll[i].correlation);
        qc_sb_append(&signals, ",\"strength\":");
        qc_sb_append_json_number(&signals, ll[i].strength);
        qc_sb_append(&signals, "}");
    }
    qc_sb_append(&signals, "]");
    char iso[40];
    qc_api_iso_now(iso, sizeof(iso));
    qc_sb_t file_json;
    qc_sb_init(&file_json);
    qc_sb_append(&file_json, "{\"timestamp\":");
    qc_sb_append_json_string(&file_json, iso);
    qc_sb_append(&file_json, ",\"signals\":");
    qc_sb_append(&file_json, qc_sb_cstr(&signals));
    qc_sb_append(&file_json, ",\"universe\":[");
    for (size_t i = 0; i < mat.n_symbols; ++i) {
        if (i) qc_sb_append(&file_json, ",");
        qc_sb_append_json_string(&file_json, mat.symbols[i]);
    }
    qc_sb_append(&file_json, "]}");
    char path[640];
    data_path(app, "alpha_signals.json", path, sizeof(path));
    qc_api_write_atomic(path, qc_sb_cstr(&file_json));
    qc_sb_free(&file_json);
    qc_sb_free(&signals);
    free(ll);
    qc_price_matrix_free(&mat);
    qc_sb_t sb;
    qc_sb_init(&sb);
    qc_sb_appendf(&sb, "{\"status\":\"success\",\"signals_found\":%zu}", found);
    qc_api_reply(res, 200, &sb);
    return 0;
}

int h_alpha_signals(void *ctx, const qc_http_request_t *req, qc_http_response_t *res) {
    (void)req;
    qc_app_t *app = ctx;
    char path[640];
    data_path(app, "alpha_signals.json", path, sizeof(path));
    qc_api_read_json_or(path, "{\"signals\":[]}", res);
    return 0;
}
