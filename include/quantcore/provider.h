/* Market data provider (port of python/quantcore/data/provider.py).
 *
 * Offline path (always built): read daily OHLCV CSV files converted from the
 * shipped parquet cache (data/csv/equities/<SYMBOL>.csv).
 *
 * Online path (built only when libcurl headers are present, QC_HAVE_CURL):
 * Stooq daily CSV fetch with a 10 s timeout. If the headers are missing the
 * fetch function returns -1 and sets qc_provider_last_error().
 */
#ifndef QUANTCORE_PROVIDER_H
#define QUANTCORE_PROVIDER_H

#include "types.h"
#include <stddef.h>

/* Parses OHLCV CSV text with columns Date,Open,High,Low,Close,Volume.
 * Returns 0 and sets *n_out. */
int qc_provider_parse_csv_string(const char *csv, qc_bar_t *out, size_t cap, size_t *n_out);

int qc_provider_load_csv(const char *path, qc_bar_t *out, size_t cap, size_t *n_out);

/* Loads <data_dir>/csv/equities/<SYMBOL>.csv (symbol is upper-cased). */
int qc_provider_load_symbol(const char *data_dir, const char *symbol, qc_bar_t *out, size_t cap,
                            size_t *n_out);

/* Maps BTC-USD -> btcusd, AAPL -> aapl.us. Returns out, or NULL if unsupported. */
const char *qc_provider_stooq_symbol(const char *symbol, char *out, size_t cap);

/* Fetches daily bars from Stooq (requires QC_HAVE_CURL). */
int qc_provider_fetch_ohlcv(const char *symbol, const char *period, const char *interval,
                            qc_bar_t *out, size_t cap, size_t *n_out);

const char *qc_provider_last_error(void);

#endif /* QUANTCORE_PROVIDER_H */
