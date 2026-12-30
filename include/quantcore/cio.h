/* CIO attribution and the durable veto counter
 * (ports of python/quantcore/cio/attribution.py and veto_counter.py). */
#ifndef QUANTCORE_CIO_H
#define QUANTCORE_CIO_H

#include "paper_ledger.h"

#define QC_CIO_NOTES                                                                          \
    "capital_protected, execution_alpha_bps and sharpe_30d are not measured from the "        \
    "current ledger data and are returned as null"
#define QC_CIO_UNAVAILABLE_COUNT 3

typedef struct {
    int has_total_equity;
    double total_equity;
    double total_pnl;
    int has_avg_slippage;
    double avg_slippage_bps;
    int vetoes_triggered;
    int trades_executed;
    char error[128];
} qc_cio_metrics_t;

/* veto_count.json: {"vetoes": N}, atomic replace on write. */
int qc_veto_read(const char *path);
void qc_veto_write(const char *path, int count);
int qc_veto_increment(const char *path);

/* ledger may be NULL (then total_equity/avg_slippage are absent, total_pnl 0,
 * error = "Broker unavailable"). Returns 0. */
int qc_cio_metrics(const qc_paper_ledger_t *ledger, const char *veto_path,
                   qc_cio_metrics_t *out);

#endif /* QUANTCORE_CIO_H */
