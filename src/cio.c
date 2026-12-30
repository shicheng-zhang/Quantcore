#include "quantcore/cio.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static double py_round2(double x) {
    if (!isfinite(x)) return x;
    return rint(x * 100.0) / 100.0;
}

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

int qc_veto_read(const char *path) {
    if (path == NULL) return 0;
    FILE *f = fopen(path, "rb");
    if (f == NULL) return 0;
    char buf[256];
    const size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = '\0';
    const char *p = strstr(buf, "\"vetoes\"");
    if (p == NULL) return 0;
    p = strchr(p, ':');
    if (p == NULL) return 0;
    char *end = NULL;
    const long v = strtol(p + 1, &end, 10);
    if (end == p + 1 || v < 0) return 0;
    return (int)v;
}

void qc_veto_write(const char *path, int count) {
    if (path == NULL) return;
    mkdir_parents(path);
    char tmp[600];
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    FILE *f = fopen(tmp, "w");
    if (f == NULL) return;
    fprintf(f, "{\"vetoes\": %d}", count);
    fflush(f);
    fsync(fileno(f));
    fclose(f);
    if (rename(tmp, path) != 0) remove(tmp);
}

int qc_veto_increment(const char *path) {
    const int count = qc_veto_read(path) + 1;
    qc_veto_write(path, count);
    return count;
}

int qc_cio_metrics(const qc_paper_ledger_t *ledger, const char *veto_path, qc_cio_metrics_t *out) {
    if (out == NULL) return -1;
    memset(out, 0, sizeof(*out));
    out->vetoes_triggered = qc_veto_read(veto_path);
    if (ledger == NULL) {
        out->total_pnl = 0.0;
        snprintf(out->error, sizeof(out->error), "Broker unavailable");
        return 0;
    }
    qc_ledger_state_t state;
    if (qc_ledger_get_state((qc_paper_ledger_t *)ledger, &state) != 0) {
        snprintf(out->error, sizeof(out->error), "ledger read failed");
        return 0;
    }
    double cost_basis = 0.0;
    for (size_t i = 0; i < state.n_positions; ++i) {
        cost_basis += state.positions[i].qty * state.positions[i].avg_cost;
    }
    out->has_total_equity = 1;
    out->total_equity = py_round2(state.cash + cost_basis);
    out->total_pnl = py_round2(state.cash + cost_basis - state.initial_cash);
    out->trades_executed = qc_ledger_trade_count((qc_paper_ledger_t *)ledger);
    double avg = 0.0;
    int count = 0;
    if (qc_ledger_avg_slippage((qc_paper_ledger_t *)ledger, &avg, &count) == 0 && count > 0) {
        out->has_avg_slippage = 1;
        out->avg_slippage_bps = py_round2(avg);
    }
    return 0;
}
