/* Hive-Mind / StatArb daemon (port of python/quantcore/hivemind/quant_daemon.py).
 *
 * Scans the local CSV universe for cointegrated-style pairs with the C
 * stat-arb core (OLS hedge ratio, OU half-life, spread z-score and Sharpe),
 * applies the satellite sentiment veto (increments the durable veto counter
 * when a signal fights strongly one-sided news), publishes the best pair to
 * data/hivemind.dat, and writes data/stat_arb_ui.json and data/hivemind_ui.json.
 *
 * Difference from the Python daemon: the Engle-Granger p-value needs
 * statsmodels distribution tables, so pairs are filtered by half-life range
 * [1, 200] and pvalue is reported as null.
 */
#ifndef NEXUS_HIVEMIND_DAEMON_H
#define NEXUS_HIVEMIND_DAEMON_H

#include <stddef.h>

typedef struct {
    char pair[48];
    char s1[16];
    char s2[16];
    double beta;
    double pvalue; /* NAN -> null */
    double half_life;
    double cv_sharpe;
    double current_z;
    int signal;
} qc_statarb_pair_t;

/* Scans pairs from SPY/IVV/GLD/IAU/BTC-USD/ETH-USD present in local CSVs.
 * Returns the number of pairs found, sorted by cv_sharpe descending. */
int qc_statarb_scan_pairs(const char *data_dir, qc_statarb_pair_t *out, int max_pairs);

/* One daemon iteration (scan, veto check, publish, write UI files). */
int qc_hivemind_daemon_step(const char *data_dir);

/* Runs step every 10 seconds until *stop_flag becomes non-zero (or stop_flag
 * is NULL, which runs until the process is stopped). */
int qc_hivemind_daemon_run(const char *data_dir, volatile int *stop_flag);

#endif /* NEXUS_HIVEMIND_DAEMON_H */
