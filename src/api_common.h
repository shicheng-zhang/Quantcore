/* Shared declarations for the C API handlers (internal header). */
#ifndef QUANTCORE_API_COMMON_H
#define QUANTCORE_API_COMMON_H

#include "quantcore/http_server.h"
#include "quantcore/broker.h"
#include "quantcore/json.h"
#include "quantcore/types.h"

typedef struct {
    char root[512];
    char data_dir[512];
    char web_dir[512];
    qc_paper_broker_t broker;
    int broker_ok;
    volatile int stop_flag;
} qc_app_t;

/* Returns 0 when allowed; when refused writes the 403 response and returns -1. */
int qc_api_control(const qc_http_request_t *req, qc_http_response_t *res);

/* Copies sb into the response (status) and frees sb. */
void qc_api_reply(qc_http_response_t *res, int status, qc_sb_t *sb);

/* Builds a degraded JSON response: {"error":...,"degraded":true, <extra>}.
 * extra_fields is raw object content without outer braces (may be NULL or ""). */
void qc_api_degraded(qc_http_response_t *res, const char *component, const char *detail,
                     const char *extra_fields);

int qc_api_valid_symbol(const char *s);
void qc_api_upper_symbol(const char *s, char out[QC_MAX_SYMBOL]);

/* Validates a paper order JSON body. Returns 0 and fills fields, or -1 with a
 * message in err. */
int qc_api_parse_order(const char *body, char *symbol, char *side, double *qty, char *algo,
                       char *err, size_t errcap);

/* Tracked symbols: CSV files under <data>/csv/equities sorted, minus the
 * removed list file. Returns count. */
int qc_api_symbols(const qc_app_t *app, char out[][QC_MAX_SYMBOL], int max);

int qc_api_write_atomic(const char *path, const char *data);
void qc_api_iso_now(char *out, size_t cap);
int qc_api_read_capped(const char *path, char **out, size_t max_bytes);
void qc_api_read_json_or(const char *path, const char *fallback, qc_http_response_t *res);

/* Route handlers implemented in api_extra.c. */
int h_exec_simulate(void *ctx, const qc_http_request_t *req, qc_http_response_t *res);
int h_nexus_telemetry(void *ctx, const qc_http_request_t *req, qc_http_response_t *res);
int h_nexus_start(void *ctx, const qc_http_request_t *req, qc_http_response_t *res);
int h_nexus_logs(void *ctx, const qc_http_request_t *req, qc_http_response_t *res);
int h_ghost_execute(void *ctx, const qc_http_request_t *req, qc_http_response_t *res);
int h_ghost_status(void *ctx, const qc_http_request_t *req, qc_http_response_t *res);
int h_day_analyze(void *ctx, const qc_http_request_t *req, qc_http_response_t *res);
int h_intraday_backtest(void *ctx, const qc_http_request_t *req, qc_http_response_t *res);
int h_scalp(void *ctx, const qc_http_request_t *req, qc_http_response_t *res);
int h_day_alerts(void *ctx, const qc_http_request_t *req, qc_http_response_t *res);
int h_rl_train(void *ctx, const qc_http_request_t *req, qc_http_response_t *res);
int h_hivemind_start(void *ctx, const qc_http_request_t *req, qc_http_response_t *res);
int h_hivemind_status(void *ctx, const qc_http_request_t *req, qc_http_response_t *res);
int h_hivemind_logs(void *ctx, const qc_http_request_t *req, qc_http_response_t *res);
int h_statarb_status(void *ctx, const qc_http_request_t *req, qc_http_response_t *res);
int h_tm_run(void *ctx, const qc_http_request_t *req, qc_http_response_t *res);
int h_tm_report(void *ctx, const qc_http_request_t *req, qc_http_response_t *res);
int h_macro_state(void *ctx, const qc_http_request_t *req, qc_http_response_t *res);
int h_alt_feed(void *ctx, const qc_http_request_t *req, qc_http_response_t *res);
int h_vol_surface(void *ctx, const qc_http_request_t *req, qc_http_response_t *res);
int h_vol_chain(void *ctx, const qc_http_request_t *req, qc_http_response_t *res);
int h_mlops_health(void *ctx, const qc_http_request_t *req, qc_http_response_t *res);
int h_gauntlet(void *ctx, const qc_http_request_t *req, qc_http_response_t *res);
int h_seed_force(void *ctx, const qc_http_request_t *req, qc_http_response_t *res);
int h_seed_status(void *ctx, const qc_http_request_t *req, qc_http_response_t *res);
int h_hrp(void *ctx, const qc_http_request_t *req, qc_http_response_t *res);
int h_validation(void *ctx, const qc_http_request_t *req, qc_http_response_t *res);
int h_backtest(void *ctx, const qc_http_request_t *req, qc_http_response_t *res);
int h_alpha_scan(void *ctx, const qc_http_request_t *req, qc_http_response_t *res);
int h_alpha_signals(void *ctx, const qc_http_request_t *req, qc_http_response_t *res);

/* Page routes (Phase 8 static HTML). */
int h_page_dashboard(void *ctx, const qc_http_request_t *req, qc_http_response_t *res);
int h_page_trends(void *ctx, const qc_http_request_t *req, qc_http_response_t *res);
int h_page_predictions(void *ctx, const qc_http_request_t *req, qc_http_response_t *res);
int h_page_execution(void *ctx, const qc_http_request_t *req, qc_http_response_t *res);
int h_page_signals(void *ctx, const qc_http_request_t *req, qc_http_response_t *res);
int h_page_research(void *ctx, const qc_http_request_t *req, qc_http_response_t *res);
int h_page_nexus(void *ctx, const qc_http_request_t *req, qc_http_response_t *res);
int h_page_alpha(void *ctx, const qc_http_request_t *req, qc_http_response_t *res);
int h_page_backtest(void *ctx, const qc_http_request_t *req, qc_http_response_t *res);
int h_page_paper_trading(void *ctx, const qc_http_request_t *req, qc_http_response_t *res);
int h_page_statarb(void *ctx, const qc_http_request_t *req, qc_http_response_t *res);
int h_page_hivemind(void *ctx, const qc_http_request_t *req, qc_http_response_t *res);
int h_page_sim_lab(void *ctx, const qc_http_request_t *req, qc_http_response_t *res);
int h_page_ops(void *ctx, const qc_http_request_t *req, qc_http_response_t *res);
int h_page_alt_data(void *ctx, const qc_http_request_t *req, qc_http_response_t *res);
int h_page_rl_lab(void *ctx, const qc_http_request_t *req, qc_http_response_t *res);
int h_page_cio(void *ctx, const qc_http_request_t *req, qc_http_response_t *res);
int h_page_time_machine(void *ctx, const qc_http_request_t *req, qc_http_response_t *res);
int h_page_alpha_decay(void *ctx, const qc_http_request_t *req, qc_http_response_t *res);
int h_page_volatility(void *ctx, const qc_http_request_t *req, qc_http_response_t *res);
int h_page_macro(void *ctx, const qc_http_request_t *req, qc_http_response_t *res);
int h_page_day_trading(void *ctx, const qc_http_request_t *req, qc_http_response_t *res);

#endif /* QUANTCORE_API_COMMON_H */
