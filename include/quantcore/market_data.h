/* Aligned close-price matrix helper for research endpoints (HRP, backtest,
 * alpha scan, gauntlet).
 *
 * Loads <data_dir>/csv/equities/<SYM>.csv for each requested symbol, then
 * keeps rows whose date is present in every loaded symbol (intersection).
 * The Python engine aligned by outer join + ffill + dropna; an intersection
 * gives the same clean matrix when histories overlap and avoids look-ahead
 * on symbols with shorter history.
 */
#ifndef QUANTCORE_MARKET_DATA_H
#define QUANTCORE_MARKET_DATA_H

#include "types.h"
#include <stddef.h>
#include <stdint.h>

#define QC_ALIGN_MAX_SYMBOLS 16

typedef struct {
    size_t n_symbols;
    size_t n_days;
    char symbols[QC_ALIGN_MAX_SYMBOLS][QC_MAX_SYMBOL];
    int64_t *dates_ns; /* n_days entries, ascending */
    double *prices;    /* n_days * n_symbols row-major, closes */
} qc_price_matrix_t;

void qc_price_matrix_free(qc_price_matrix_t *m);

/* symbols_csv: comma-separated list (max 16). Returns 0 and fills out (possibly
 * with n_symbols=0 when no CSV is found), or -1 on allocation errors. */
int qc_load_aligned_closes(const char *data_dir, const char *symbols_csv, qc_price_matrix_t *out);

/* Returns count of CSV symbols present under <data_dir>/csv/equities, written
 * to names (each max_len bytes) sorted alphabetically. */
int qc_list_csv_symbols(const char *data_dir, char names[][QC_MAX_SYMBOL], int max_names);

#endif /* QUANTCORE_MARKET_DATA_H */
