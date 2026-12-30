/* Macro desk: FRED daily series regime (port of python/quantcore/macro/fred_macro.py).
 *
 * Classify is a fixed-threshold heuristic, not an econometric model:
 *   VIX > 25 or US10Y > 5%         -> RISK-OFF (red), cash and gold
 *   US10Y < 3.5% and DXY < 102     -> STAGFLATION (yellow), commodities
 *   otherwise                      -> RISK-ON (green)
 *
 * Live FRED fetch is built only with QC_HAVE_CURL (not compiled when curl
 * headers are missing). Offline: fresh cache -> OK, stale cache -> CACHED,
 * no cache -> NOT_CONNECTED.
 */
#ifndef QUANTCORE_MACRO_H
#define QUANTCORE_MACRO_H

#include "json.h"
#include <stdint.h>
#include <time.h>

#define QC_MACRO_CACHE_TTL_SECONDS 3600
#define QC_MACRO_SOURCE "FRED daily series: VIXCLS, DGS10, DTWEXBGS"

typedef struct {
    int has_vix, has_us10y, has_dxy;
    double vix, us10y, dxy;
    char vix_date[16], us10y_date[16], dxy_date[16];
} qc_macro_series_t;

void qc_macro_classify(double vix, double us10y, double dxy, const char **regime,
                       const char **color, const char **rotation);

/* Parses a FRED CSV (header then date,value rows), using the last valid value.
 * Values "", ".", "NA" are skipped. Returns 0, or -1 if no observations. */
int qc_macro_parse_fred_csv(const char *csv, double *value, char *date, size_t date_cap);

/* Writes <data_dir>/macro_fred.json (atomic replace). fetched_at is Unix
 * seconds. Returns 0 or -1. */
int qc_macro_save_cache(const char *data_dir, int64_t fetched_at, const qc_macro_series_t *series);

/* GET /api/macro/state JSON. */
int qc_macro_get_regime_json(const char *data_dir, qc_sb_t *out);

/* Returns 1 if cached data is usable, filling series and fetched_at. */
int qc_macro_load_cache(const char *data_dir, int64_t *fetched_at, qc_macro_series_t *series);

#endif /* QUANTCORE_MACRO_H */
