/* Day trading desk (ports of the Python day_trading modules and
 * python/quantcore/research/intraday_backtester.py).
 *
 * Offline mode has no live 5-minute provider, so intraday bars are generated
 * with a stable per-symbol seed (the Python engine does the same fallback,
 * but with numpy's RNG; the C RNG is self-contained, so values differ while
 * structure and signal logic match).
 */
#ifndef QUANTCORE_DAY_TRADING_H
#define QUANTCORE_DAY_TRADING_H

#include "json.h"
#include "types.h"
#include <stddef.h>

#define QC_INTRADAY_MAX_BARS 2048

/* Wilder RSI using pandas ewm(alpha=1/window, adjust=True, min_periods=window),
 * matching IntradaySignalEngine.calculate_rsi and IntradayEngine. NAN before
 * the window fills. out must hold n values. Returns 0. */
int qc_wilder_rsi(const double *closes, size_t n, int window, double *out);

/* Wilder ATR: true range smoothed with ewm(alpha=1/window, adjust=False,
 * min_periods=window), matching calculate_atr(method='wilder'). NAN before
 * the window fills. out holds n values. Returns 0. */
int qc_wilder_atr(const qc_bar_t *bars, size_t n, int window, double *out);

/* Stable synthetic intraday OHLCV bars. Returns 0, or -1 on bad arguments or
 * when cap is too small for the requested series. */
int qc_intraday_generate(const char *symbol, const char *interval, const char *period,
                         qc_bar_t *out, size_t cap, size_t *n_out);

/* POST /api/day_trading/analyze/{symbol} style JSON.
 * macro_regime may be NULL, "RISK-ON", "RISK-OFF", or "STAGFLATION". */
int qc_intraday_analyze_json(const char *symbol, const char *interval, const char *period,
                             const char *macro_regime, int apply_macro_gate, qc_sb_t *out);

/* GET /api/day_trading/alerts style JSON: {"alerts":[...],"timestamp":...,"scanned":N}. */
int qc_tactical_scan_json(const char *symbols_csv, const char *macro_regime, qc_sb_t *out);

/* GET /api/intraday/backtest/{symbol} style JSON (opening range breakout). */
int qc_intraday_orb_backtest_json(const char *symbol, const char *interval, qc_sb_t *out);

#endif /* QUANTCORE_DAY_TRADING_H */
