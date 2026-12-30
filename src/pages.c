/* Static page handlers: serve the flattened HTML files in web/static/pages/.
 * Phase 8 replaced the Jinja templates with static HTML; page data loads from
 * the JSON API in the browser. */
#include "api_common.h"

#include <stdio.h>

static int serve_page(void *ctx, const char *name, qc_http_response_t *res) {
    const qc_app_t *app = ctx;
    char root[640], rel[128];
    snprintf(root, sizeof(root), "%s/static", app->web_dir);
    snprintf(rel, sizeof(rel), "pages/%s.html", name);
    if (qc_http_serve_static_file(root, rel, res) != 0) {
        qc_http_res_error(res, 404, "Not Found");
    }
    return 0;
}

#define PAGE_HANDLER(fn, name)                                                       \
    int fn(void *ctx, const qc_http_request_t *req, qc_http_response_t *res) {        \
        (void)req;                                                                    \
        return serve_page(ctx, name, res);                                            \
    }

PAGE_HANDLER(h_page_dashboard, "dashboard")
PAGE_HANDLER(h_page_trends, "trends")
PAGE_HANDLER(h_page_predictions, "predictions")
PAGE_HANDLER(h_page_execution, "execution")
PAGE_HANDLER(h_page_signals, "signals")
PAGE_HANDLER(h_page_research, "research")
PAGE_HANDLER(h_page_nexus, "nexus")
PAGE_HANDLER(h_page_alpha, "alpha")
PAGE_HANDLER(h_page_backtest, "backtest")
PAGE_HANDLER(h_page_paper_trading, "paper_trading")
PAGE_HANDLER(h_page_statarb, "statarb")
PAGE_HANDLER(h_page_hivemind, "hivemind")
PAGE_HANDLER(h_page_sim_lab, "sim_lab")
PAGE_HANDLER(h_page_ops, "ops")
PAGE_HANDLER(h_page_alt_data, "alt_data")
PAGE_HANDLER(h_page_rl_lab, "rl_lab")
PAGE_HANDLER(h_page_cio, "cio")
PAGE_HANDLER(h_page_time_machine, "time_machine")
PAGE_HANDLER(h_page_alpha_decay, "alpha_decay")
PAGE_HANDLER(h_page_volatility, "volatility")
PAGE_HANDLER(h_page_macro, "macro")
PAGE_HANDLER(h_page_day_trading, "day_trading")
