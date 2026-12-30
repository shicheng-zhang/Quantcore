/* Institutional execution algorithms (port of python/quantcore/execution/algos.py).
 *
 * Works on caller-supplied bar arrays (no network inside). Slices an order
 * with the unified Almgren-Chriss model and compares it with the benchmark
 * VWAP and a single-slice market order.
 */
#ifndef QUANTCORE_EXEC_ALGOS_H
#define QUANTCORE_EXEC_ALGOS_H

#include "types.h"
#include <stddef.h>

typedef struct {
    char symbol[QC_MAX_SYMBOL];
    char algo[8];
    long target_shares;
    long executed_shares;
    double benchmark_vwap;
    double avg_execution_price;
    double slippage_bps;
    double market_slippage_bps;
    double savings_vs_market;
} qc_exec_result_t;

/* algo: "MARKET", "TWAP", or "VWAP". Uses the 5-minute interval scaling
 * (78 bars per day) of the Python default. Returns 0 or -1 on bad input. */
int qc_exec_simulate(const char *symbol, long total_shares, const char *algo,
                     const double *prices, const double *volumes, size_t n,
                     qc_exec_result_t *out);

#endif /* QUANTCORE_EXEC_ALGOS_H */
