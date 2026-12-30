/* Shared-memory bridge between the Hive-Mind publisher and the Nexus engine.
 * Layout matches the Python ctypes struct in hivemind/quant_daemon.py: 605
 * bytes, pack(1). Checked at compile time so the file format cannot drift.
 */
#ifndef NEXUS_SHARED_BRIDGE_H
#define NEXUS_SHARED_BRIDGE_H

#include <stdint.h>

#define HIVEMIND_MAX_ASSETS 20
#define HIVEMIND_SYMBOL_LEN 16
#define HIVEMIND_STATE_SIZE 605

#pragma pack(push, 1)
typedef struct HiveMindState {
    uint64_t sequence;
    uint64_t py_timestamp;
    uint32_t num_assets;
    char symbols[HIVEMIND_MAX_ASSETS][HIVEMIND_SYMBOL_LEN];
    double target_weights[HIVEMIND_MAX_ASSETS];
    double regime_vol;

    int8_t statarb_signal;
    double statarb_hedge_ratio;
    double statarb_spread_z;
    char statarb_pair_s1[HIVEMIND_SYMBOL_LEN];
    char statarb_pair_s2[HIVEMIND_SYMBOL_LEN];

    uint64_t cpp_timestamp;
    double portfolio_value;
    double total_slippage;
    double realized_pnl;
    uint32_t orders_sent;
    uint32_t orders_filled;
    double simulated_pnl;
} HiveMindState;
#pragma pack(pop)

_Static_assert(sizeof(HiveMindState) == HIVEMIND_STATE_SIZE,
               "HiveMindState size mismatch with the Python ctypes layout (605 bytes)");
_Static_assert(__builtin_offsetof(HiveMindState, target_weights) == 340, "target_weights offset");
_Static_assert(__builtin_offsetof(HiveMindState, statarb_signal) == 508, "statarb_signal offset");
_Static_assert(__builtin_offsetof(HiveMindState, cpp_timestamp) == 557, "cpp_timestamp offset");
_Static_assert(__builtin_offsetof(HiveMindState, simulated_pnl) == 597, "simulated_pnl offset");

#endif /* NEXUS_SHARED_BRIDGE_H */
