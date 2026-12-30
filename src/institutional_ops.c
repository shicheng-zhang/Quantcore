/* InstitutionalOps: kill switch, surveillance flag and SOR split. */
#include "nexus/engine_sim.h"
#include "nexus/rng.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static uint64_t steady_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

void nexus_ops_init(nexus_institutional_ops_t *ops, double dark_pct_default) {
    if (ops == NULL) return;
    memset(ops, 0, sizeof(*ops));
    double pct = dark_pct_default;
    const char *env = getenv("QUANTCORE_DARK_PCT");
    if (env != NULL && *env != '\0') {
        char *end = NULL;
        const double parsed = strtod(env, &end);
        if (end != env && *end == '\0' && parsed >= 0.0 && parsed <= 1.0) {
            pct = parsed;
        } else {
            fprintf(stderr, "[SOR] QUANTCORE_DARK_PCT=%s is invalid or outside [0,1]; using %.2f\n",
                    env, pct);
        }
    }
    ops->dark_pct = pct;
    atomic_init(&ops->kill_switch, false);
    atomic_init(&ops->halt_timestamp, 0);
    atomic_init(&ops->regulatory_halt, false);
    atomic_init(&ops->lit_venue_fills, 0);
    atomic_init(&ops->dark_pool_fills, 0);
    atomic_init(&ops->spoofing_flags, 0);
    atomic_init(&ops->dark_pool_improvement_bps, 0.0);
    pthread_mutex_init(&ops->mutex, NULL);
    ops->rng_state = 0xC0FFEE123456789ULL;
    snprintf(ops->halt_reason, sizeof(ops->halt_reason), "NOMINAL");
}

void nexus_ops_destroy(nexus_institutional_ops_t *ops) {
    if (ops == NULL) return;
    pthread_mutex_destroy(&ops->mutex);
}

double nexus_ops_dark_pct(const nexus_institutional_ops_t *ops) {
    return ops != NULL ? ops->dark_pct : 0.30;
}

void nexus_ops_route_order(nexus_institutional_ops_t *ops, uint64_t qty, double price) {
    (void)price;
    if (ops == NULL || atomic_load(&ops->kill_switch)) return;
    const double pct = nexus_ops_dark_pct(ops);
    const uint64_t dark_qty = (uint64_t)((double)qty * pct);
    const uint64_t lit_qty = qty - dark_qty;
    atomic_fetch_add(&ops->lit_venue_fills, lit_qty);
    atomic_fetch_add(&ops->dark_pool_fills, dark_qty);
    const double improvement_bps = 0.5 + nexus_rng_uniform(&ops->rng_state) * 1.5;
    atomic_store(&ops->dark_pool_improvement_bps, improvement_bps);
}

int nexus_ops_check_surveillance(nexus_institutional_ops_t *ops, const char *flag_path) {
    if (ops == NULL || flag_path == NULL) return 0;
    if (atomic_load(&ops->regulatory_halt)) return 0;
    FILE *f = fopen(flag_path, "r");
    if (f == NULL) return 0;
    fclose(f);
    remove(flag_path);
    atomic_store(&ops->regulatory_halt, true);
    atomic_store(&ops->kill_switch, true);
    atomic_store(&ops->halt_timestamp, steady_ns());
    pthread_mutex_lock(&ops->mutex);
    snprintf(ops->halt_reason, sizeof(ops->halt_reason), "REGULATORY_HALT: SPOOFING_DETECTED");
    pthread_mutex_unlock(&ops->mutex);
    return 1;
}

void nexus_ops_manual_kill(nexus_institutional_ops_t *ops, const char *reason) {
    if (ops == NULL) return;
    atomic_store(&ops->kill_switch, true);
    atomic_store(&ops->halt_timestamp, steady_ns());
    pthread_mutex_lock(&ops->mutex);
    snprintf(ops->halt_reason, sizeof(ops->halt_reason), "%s", reason != NULL ? reason : "MANUAL_KILL");
    pthread_mutex_unlock(&ops->mutex);
}

void nexus_ops_reset(nexus_institutional_ops_t *ops) {
    if (ops == NULL) return;
    atomic_store(&ops->kill_switch, false);
    atomic_store(&ops->regulatory_halt, false);
    pthread_mutex_lock(&ops->mutex);
    snprintf(ops->halt_reason, sizeof(ops->halt_reason), "NOMINAL");
    pthread_mutex_unlock(&ops->mutex);
    atomic_fetch_add(&ops->spoofing_flags, 1);
}

void nexus_ops_halt_reason(const nexus_institutional_ops_t *ops, char *out, size_t cap) {
    if (out == NULL || cap == 0) return;
    out[0] = '\0';
    if (ops == NULL) return;
    pthread_mutex_lock((pthread_mutex_t *)&ops->mutex);
    snprintf(out, cap, "%s", ops->halt_reason);
    pthread_mutex_unlock((pthread_mutex_t *)&ops->mutex);
}
