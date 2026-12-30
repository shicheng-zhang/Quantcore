/* Cross-sectional momentum backtester (port of python/quantcore/research/backtester.py).
 *
 * The core takes a clean price matrix (n_days rows, n_assets columns, row-major,
 * no NaNs) after the caller has aligned dates and forward-filled. Weights use
 * information through day i and earn day i+1 returns (no look-ahead).
 *
 * Metric units: total_return, cagr, max_dd are fractions of equity (0.10 = 10%);
 * sharpe is annualized; avg_daily_turnover is a fraction of the book per day
 * (0.5 = half the book traded per day).
 */
#ifndef QUANTCORE_BACKTESTER_H
#define QUANTCORE_BACKTESTER_H

#include <stddef.h>

typedef struct {
    double total_return;
    double cagr;
    double sharpe;
    double max_dd;
    double avg_daily_turnover;
} qc_backtest_metrics_t;

/* Returns 0 on success. Returns -1 for invalid arguments: NULL prices/out,
 * n_assets < 2, lookback < 1, or n_days <= lookback.
 * out_equity and out_drawdown may be NULL; when non-NULL they must hold
 * n_days doubles. */
int qc_backtest_cross_sectional_momentum(const double *prices, size_t n_days, size_t n_assets,
                                         int lookback, double slippage_bps, double *out_equity,
                                         double *out_drawdown, qc_backtest_metrics_t *out);

#endif /* QUANTCORE_BACKTESTER_H */
