/* mmap wrapper for the HiveMind shared state file (data/hivemind.dat). */
#ifndef NEXUS_HIVEMIND_H
#define NEXUS_HIVEMIND_H

#include "shared_bridge.h"
#include <stddef.h>
#include <stdint.h>

typedef struct {
    int fd;
    HiveMindState *state;
    size_t size;
    int mapped;
} nexus_hivemind_t;

int nexus_hivemind_open(nexus_hivemind_t *hm, const char *path);
void nexus_hivemind_close(nexus_hivemind_t *hm);

/* Publishes target weights and bumps the sequence counter last. */
int nexus_hivemind_publish_weights(nexus_hivemind_t *hm, uint64_t py_timestamp, uint32_t n_assets,
                                   const char *const *symbols, const double *weights,
                                   double regime_vol);

/* Copies the current shared state out. */
void nexus_hivemind_read(nexus_hivemind_t *hm, HiveMindState *out);

/* Engine feedback updates (atomic read-modify-write under a process mutex). */
void nexus_hivemind_add_slippage(nexus_hivemind_t *hm, double slippage_usd, uint32_t orders);
void nexus_hivemind_add_simulated_pnl(nexus_hivemind_t *hm, double pnl, uint32_t orders);
void nexus_hivemind_set_portfolio_value(nexus_hivemind_t *hm, double value);

#endif /* NEXUS_HIVEMIND_H */
