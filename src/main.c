/* QuantCore C binary entry point.
 *
 * Commands:
 *   quantcore serve [--host H] [--port N] [--data DIR] [--web DIR] [--root DIR]
 *   quantcore engine [--duration-ms N]
 *   quantcore hivemind [--data DIR]
 *   quantcore surveil [--data DIR]
 *   quantcore supervisor start|stop|status <nexus|hivemind|surveillance> [--data DIR] [--root DIR]
 *   quantcore ledger-verify <path>
 *   quantcore paper state|reset|order SYMBOL SIDE QTY ALGO [--price P] [--data DIR]
 *   quantcore version
 */
#include "api_common.h"
#include "quantcore/broker.h"
#include "quantcore/http_server.h"
#include "quantcore/json.h"
#include "quantcore/paper_ledger.h"
#include "nexus/audit_ledger.h"
#include "nexus/engine_main.h"
#include "nexus/hivemind_daemon.h"
#include "nexus/supervisor.h"

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

extern const qc_route_t qc_api_routes[];
extern size_t qc_api_route_count(void);

static volatile int g_stop = 0;
static volatile int *g_server_stop = NULL;

static void on_signal(int sig) {
    (void)sig;
    g_stop = 1;
    if (g_server_stop != NULL) *g_server_stop = 1;
    nexus_engine_request_stop();
}

static void mkdir_parents(const char *path) {
    if (path == NULL) return;
    char buf[512];
    snprintf(buf, sizeof(buf), "%.511s", path);
    char *slash = strrchr(buf, '/');
    if (slash == NULL) return;
    *slash = '\0';
    for (char *p = buf + 1; *p; ++p) {
        if (*p == '/') { *p = '\0'; mkdir(buf, 0755); *p = '/'; }
    }
    mkdir(buf, 0755);
}

static void ensure_dir(const char *path) {
    if (path == NULL) return;
    char buf[512];
    snprintf(buf, sizeof(buf), "%.511s", path);
    for (char *p = buf + 1; *p; ++p) {
        if (*p == '/') { *p = '\0'; mkdir(buf, 0755); *p = '/'; }
    }
    mkdir(buf, 0755);
}

/* Derives the project root from web/data paths: "web" -> ".", "../web" -> "..",
 * "/x/web" -> "/x". */
static void infer_root(const char *web_dir, const char *data_dir, char *out, size_t cap) {
    const char *base = web_dir;
    const char *slash = base ? strrchr(base, '/') : NULL;
    if (slash != NULL) {
        if (strcmp(slash, "/web") == 0 || strcmp(slash, "/static") == 0) {
            size_t n = (size_t)(slash - base);
            if (n == 0) {
                snprintf(out, cap, "/");
                return;
            }
            if (n >= cap) n = cap - 1;
            memcpy(out, base, n);
            out[n] = '\0';
            return;
        }
    }
    if (web_dir != NULL && strcmp(web_dir, "web") != 0) {
        /* Fall back to parent of data_dir when it ends with /data. */
        if (data_dir != NULL) {
            const size_t dl = strlen(data_dir);
            if (dl >= 5 && strcmp(data_dir + dl - 5, "/data") == 0) {
                if (dl == 5) {
                    snprintf(out, cap, ".");
                    return;
                }
                size_t n = dl - 5;
                if (n >= cap) n = cap - 1;
                memcpy(out, data_dir, n);
                out[n] = '\0';
                return;
            }
        }
    }
    snprintf(out, cap, ".");
}

static const char *arg_value(int argc, char **argv, const char *flag, const char *def) {
    for (int i = 2; i + 1 < argc; ++i) {
        if (argv[i] != NULL && argv[i + 1] != NULL && strcmp(argv[i], flag) == 0)
            return argv[i + 1];
    }
    return def;
}

static long arg_long(int argc, char **argv, const char *flag, long def) {
    const char *v = arg_value(argc, argv, flag, NULL);
    if (v == NULL) return def;
    char *end = NULL;
    const long x = strtol(v, &end, 10);
    return end != v ? x : def;
}

static int cmd_version(void) {
    printf("quantcore %s (C)\n", "1.2.1");
    return 0;
}

static int cmd_serve(int argc, char **argv) {
    const char *host = arg_value(argc, argv, "--host", "127.0.0.1");
    const long port = arg_long(argc, argv, "--port", 8000);
    const char *data = arg_value(argc, argv, "--data", getenv("QUANTCORE_DATA_DIR"));
    if (data == NULL || data[0] == '\0') data = "data";
    const char *web = arg_value(argc, argv, "--web", "web");
    const char *root = arg_value(argc, argv, "--root", NULL);
    if (port <= 0 || port > 65535) {
        fprintf(stderr, "invalid port\n");
        return 1;
    }
    ensure_dir(data);

    qc_app_t app;
    memset(&app, 0, sizeof(app));
    if (root != NULL) snprintf(app.root, sizeof(app.root), "%s", root);
    else infer_root(web, data, app.root, sizeof(app.root));
    snprintf(app.data_dir, sizeof(app.data_dir), "%s", data);
    snprintf(app.web_dir, sizeof(app.web_dir), "%s", web);

    char db_path[640];
    snprintf(db_path, sizeof(db_path), "%s/paper_broker.db", data);
    if (qc_broker_init(&app.broker, db_path, data, 1) == 0) app.broker_ok = 1;
    else fprintf(stderr, "[quantcore] warning: paper ledger unavailable (%s)\n", db_path);

    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    signal(SIGPIPE, SIG_IGN);

    qc_http_server_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.bind_host = host;
    cfg.port = (int)port;
    cfg.web_dir = web;
    cfg.routes = (const qc_route_t *)qc_api_routes;
    cfg.n_routes = qc_api_route_count();
    cfg.ctx = &app;
    cfg.stop_flag = &app.stop_flag;
    g_server_stop = &app.stop_flag;

    const int rc = qc_http_serve(&cfg);
    if (app.broker_ok) qc_broker_destroy(&app.broker);
    return rc == 0 ? 0 : 1;
}

static int cmd_engine(int argc, char **argv) {
    nexus_engine_config_t cfg;
    nexus_engine_default_config(&cfg);
    cfg.duration_ms = (int)arg_long(argc, argv, "--duration-ms", cfg.duration_ms);
    cfg.quiet = arg_long(argc, argv, "--quiet", 0) != 0;
    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    return nexus_engine_run(&cfg) == 0 ? 0 : 1;
}

static int cmd_hivemind(int argc, char **argv) {
    const char *data = arg_value(argc, argv, "--data", getenv("QUANTCORE_DATA_DIR"));
    if (data == NULL || data[0] == '\0') data = "data";
    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    return qc_hivemind_daemon_run(data, &g_stop) == 0 ? 0 : 1;
}

static int cmd_surveil(int argc, char **argv) {
    const char *data = arg_value(argc, argv, "--data", getenv("QUANTCORE_DATA_DIR"));
    if (data == NULL || data[0] == '\0') data = "data";
    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    char path[640];
    snprintf(path, sizeof(path), "%s/runtime/surveillance.json", data);
    mkdir_parents(path);
    while (!g_stop) {
        char buf[160];
        time_t now = time(NULL);
        struct tm tm;
        gmtime_r(&now, &tm);
        char iso[32];
        strftime(iso, sizeof(iso), "%Y-%m-%dT%H:%M:%SZ", &tm);
        snprintf(buf, sizeof(buf), "{\"last_heartbeat\":\"%s\"}", iso);
        char tmp[700];
        snprintf(tmp, sizeof(tmp), "%s.tmp", path);
        FILE *f = fopen(tmp, "wb");
        if (f != NULL) {
            fwrite(buf, 1, strlen(buf), f);
            fclose(f);
            rename(tmp, path);
        }
        sleep(1);
    }
    return 0;
}

static int cmd_supervisor(int argc, char **argv) {
    if (argc < 4) {
        fprintf(stderr, "usage: quantcore supervisor start|stop|status <nexus|hivemind|surveillance>\n");
        return 2;
    }
    const char *action = argv[2];
    const char *service = argv[3];
    const char *data = arg_value(argc, argv, "--data", getenv("QUANTCORE_DATA_DIR"));
    if (data == NULL || data[0] == '\0') data = "data";
    const char *root = arg_value(argc, argv, "--root", getenv("QUANTCORE_ROOT"));
    if (root == NULL || root[0] == '\0') root = ".";
    if (strcmp(action, "start") == 0) {
        if (qc_supervisor_start(root, data, service) != 0) {
            fprintf(stderr, "failed to start %s\n", service);
            return 1;
        }
        printf("{\"status\":\"STARTED\",\"service\":\"%s\"}\n", service);
        return 0;
    }
    if (strcmp(action, "stop") == 0) {
        if (qc_supervisor_stop(data, service) != 0) {
            fprintf(stderr, "failed to stop %s\n", service);
            return 1;
        }
        printf("{\"status\":\"STOPPED\",\"service\":\"%s\"}\n", service);
        return 0;
    }
    if (strcmp(action, "status") == 0) {
        int pid = 0;
        const int running = qc_supervisor_status(data, service, &pid);
        printf("{\"service\":\"%s\",\"running\":%s,\"pid\":%d}\n", service,
               running ? "true" : "false", running ? pid : 0);
        return running ? 0 : 1;
    }
    fprintf(stderr, "unknown supervisor action: %s\n", action);
    return 2;
}

static int cmd_ledger_verify(int argc, char **argv) {
    if (argc < 3) {
        fprintf(stderr, "usage: quantcore ledger-verify <path>\n");
        return 2;
    }
    nexus_ledger_report_t rep;
    nexus_ledger_verify_file(argv[2], &rep);
    char iso[40];
    time_t now = time(NULL);
    struct tm tm;
    gmtime_r(&now, &tm);
    strftime(iso, sizeof(iso), "%Y-%m-%dT%H:%M:%SZ", &tm);
    printf("{\"valid\":%s,\"msg\":\"%s\",\"entries\":%llu,\"restarts\":%llu,\"rotations\":%llu,"
           "\"chain_breaks\":%llu,\"anomaly_count\":%llu,\"size_bytes\":%zu,\"diagnosis\":\"%s\","
           "\"checked_at\":\"%s\"}\n",
           rep.valid ? "true" : "false", rep.valid ? "Chain verified." : "Chain has anomalies.",
           (unsigned long long)rep.entries, (unsigned long long)rep.restarts,
           (unsigned long long)rep.rotations, (unsigned long long)rep.chain_breaks,
           (unsigned long long)rep.anomalies, rep.size_bytes, rep.diagnosis, iso);
    return rep.valid ? 0 : 1;
}

static int cmd_paper(int argc, char **argv) {
    if (argc < 3) {
        fprintf(stderr, "usage: quantcore paper state|reset|order ...\n");
        return 2;
    }
    const char *data = arg_value(argc, argv, "--data", getenv("QUANTCORE_DATA_DIR"));
    if (data == NULL || data[0] == '\0') data = "data";
    ensure_dir(data);
    char db_path[640];
    snprintf(db_path, sizeof(db_path), "%s/paper_broker.db", data);
    qc_paper_broker_t broker;
    if (qc_broker_init(&broker, db_path, data, 1) != 0) {
        fprintf(stderr, "cannot open paper broker db\n");
        return 1;
    }
    int rc = 0;
    if (strcmp(argv[2], "state") == 0) {
        qc_ledger_state_t st;
        qc_ledger_get_state(&broker.ledger, &st);
        printf("{\"cash\":%.2f,\"initial_cash\":%.2f,\"positions\":[", st.cash, st.initial_cash);
        for (size_t i = 0; i < st.n_positions; ++i) {
            if (i) printf(",");
            printf("[\"%s\",%.6g,%.6g]", st.positions[i].symbol, st.positions[i].qty,
                   st.positions[i].avg_cost);
        }
        printf("],\"trades\":%d}\n", qc_ledger_trade_count(&broker.ledger));
    } else if (strcmp(argv[2], "reset") == 0) {
        qc_ledger_reset(&broker.ledger);
        printf("{\"status\":\"RESET\"}\n");
    } else if (strcmp(argv[2], "order") == 0) {
        if (argc < 7 || argv[3] == NULL || argv[4] == NULL || argv[5] == NULL ||
            argv[6] == NULL) {
            fprintf(stderr, "usage: quantcore paper order SYMBOL SIDE QTY ALGO [--price P]\n");
            qc_broker_destroy(&broker);
            return 2;
        }
        const char *symbol = argv[3];
        const char *side = argv[4];
        const double qty = strtod(argv[5], NULL);
        const char *algo = argv[6];
        const char *price_arg = arg_value(argc, argv, "--price", NULL);
        int has_price = 0;
        double price = 0.0;
        if (price_arg != NULL) {
            price = strtod(price_arg, NULL);
            has_price = 1;
        }
        int simulate = 0;
        for (int i = 2; i < argc; ++i) {
            if (argv[i] != NULL && strcmp(argv[i], "--simulate") == 0) simulate = 1;
        }
        if (argc < 7) rc = 2;
        qc_order_result_t r;
        if (qc_broker_submit_order(&broker, symbol, side, qty, algo, has_price, price, simulate, &r) != 0) {
            fprintf(stderr, "order failed\n");
            qc_broker_destroy(&broker);
            return 1;
        }
        printf("{\"status\":\"%s\",\"symbol\":\"%s\",\"side\":\"%s\",\"qty\":%.6g",
               r.status, r.symbol, r.side, r.qty);
        if (strcmp(r.status, "FILLED") == 0) {
            printf(",\"fill_price\":%.2f,\"slippage_bps\":%.6g,\"commission\":%.2f,"
                   "\"theoretical_price\":%.2f,\"price_source\":\"%s\",\"risk_check\":\"%s\"",
                   r.fill_price, r.slippage_bps, r.commission, r.theoretical_price, r.price_source,
                   r.risk_check);
        } else {
            printf(",\"reason\":\"%s\",\"detail\":\"%s\"", r.reason, r.detail);
        }
        printf("}\n");
    } else {
        fprintf(stderr, "unknown paper action: %s\n", argv[2]);
        rc = 2;
    }
    qc_broker_destroy(&broker);
    return rc;
}

int main(int argc, char **argv) {
    if (argc < 2) {
        printf("QuantCore C server\n"
               "Usage: quantcore <command> [options]\n"
               "  serve [--host H] [--port N] [--data DIR] [--web DIR] [--root DIR]\n"
               "  engine [--duration-ms N]\n"
               "  hivemind [--data DIR]\n"
               "  surveil [--data DIR]\n"
               "  supervisor start|stop|status <nexus|hivemind|surveillance>\n"
               "  ledger-verify <path>\n"
               "  paper state|reset|order SYMBOL SIDE QTY ALGO [--price P] [--simulate]\n"
               "  version\n");
        return 0;
    }
    if (strcmp(argv[1], "serve") == 0) return cmd_serve(argc, argv);
    if (strcmp(argv[1], "engine") == 0) return cmd_engine(argc, argv);
    if (strcmp(argv[1], "hivemind") == 0) return cmd_hivemind(argc, argv);
    if (strcmp(argv[1], "surveil") == 0) return cmd_surveil(argc, argv);
    if (strcmp(argv[1], "supervisor") == 0) return cmd_supervisor(argc, argv);
    if (strcmp(argv[1], "ledger-verify") == 0) return cmd_ledger_verify(argc, argv);
    if (strcmp(argv[1], "paper") == 0) return cmd_paper(argc, argv);
    if (strcmp(argv[1], "version") == 0 || strcmp(argv[1], "--version") == 0) return cmd_version();
    fprintf(stderr, "unknown command: %s\n", argv[1]);
    return 2;
}
