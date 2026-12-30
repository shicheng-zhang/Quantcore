/* Time Machine stress replay, Risk Committee Gauntlet and Alpha Decay monitor
 * (ports of python/quantcore/replay/time_machine.py, risk/gauntlet.py,
 * mlops/decay_monitor.py). */
#ifndef QUANTCORE_TIME_MACHINE_H
#define QUANTCORE_TIME_MACHINE_H

#include "json.h"

typedef struct {
    const char *name;
    const char *symbol;
    const char *end_date; /* NULL = latest data */
    const char *label;
    double threshold;
} qc_tm_scenario_t;

/* Returns NULL for unknown scenario names. */
const qc_tm_scenario_t *qc_tm_scenario(const char *name);

/* Replays cached daily closes (CSV) for a scenario, writes
 * <data_dir>/time_machine_report.json and returns the report JSON. */
int qc_time_machine_run_json(const char *data_dir, const char *scenario, qc_sb_t *out);

/* Returns stored report JSON, or {"status":"IDLE"} when none exists. */
int qc_time_machine_report_json(const char *data_dir, qc_sb_t *out);

#define QC_GAUNTLET_MAX_TESTS 4

typedef struct {
    char strategy[128];
    int test_count;
    struct {
        char name[160];
        int pass;
        char detail[512];
    } tests[QC_GAUNTLET_MAX_TESTS];
    int approved;
    char rejection_reason[160];
} qc_gauntlet_result_t;

/* Evaluate a strategy submission (minimum Sharpe floor, Deflated Sharpe
 * overfit check, stress drawdown, friction at 15 bps). universe_csv may be
 * empty or NULL. Returns 0. */
int qc_gauntlet_evaluate(const char *data_dir, const char *strategy_name, double observed_sr,
                         int num_trials, const char *universe_csv, qc_gauntlet_result_t *out);

/* Gauntlet result object JSON: {"strategy","tests":[...],"verdict","rejection_reason"}. */
int qc_gauntlet_result_json(const qc_gauntlet_result_t *res, qc_sb_t *out);

/* Alpha decay health: always NO_DATA until measured evaluations exist. */
int qc_decay_health_json(qc_sb_t *out);

#endif /* QUANTCORE_TIME_MACHINE_H */
