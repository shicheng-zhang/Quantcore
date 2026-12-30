/* Standalone Nexus engine (port of nexus/src/main.cpp).
 *
 * Threads: microstructure generator, consumer (hot path), telemetry writer,
 * and ghost stress-test trigger watcher. No WebSocket feed: the engine runs
 * on the simulated microstructure stream. Telemetry is written atomically to
 * a JSON file every telemetry_interval_ms.
 */
#ifndef NEXUS_ENGINE_MAIN_H
#define NEXUS_ENGINE_MAIN_H

typedef struct {
    const char *telemetry_path;       /* default data/nexus_live.json */
    const char *ledger_path;          /* default data/audit_ledger.bin */
    const char *hivemind_path;        /* default data/hivemind.dat */
    const char *surveillance_flag_path; /* default data/surveillance_halt.flag */
    const char *ghost_trigger_path;   /* default data/ghost_trigger.json */
    double dark_pool_pct;             /* default 0.30 (QUANTCORE_DARK_PCT overrides) */
    int duration_ms;                  /* <= 0 runs until stop request/signal */
    int telemetry_interval_ms;        /* default 500 */
    int micro_interval_ms;            /* default 10 */
    double initial_mid_price;         /* default 40000.0 */
    int quiet;
} nexus_engine_config_t;

void nexus_engine_default_config(nexus_engine_config_t *cfg);
/* Returns 0 on normal shutdown, -1 on setup failure. */
int nexus_engine_run(const nexus_engine_config_t *cfg);
void nexus_engine_request_stop(void);

#endif /* NEXUS_ENGINE_MAIN_H */
