/* Heuristic execution policy (port of nexus/include/rl_policy.h, decision D1). */
#include "nexus/engine_sim.h"

static double clampd(double x, double lo, double hi) {
    if (x < lo) return lo;
    if (x > hi) return hi;
    return x;
}

nexus_rl_action_t nexus_rl_action(double spread_bps, double vol, double toxicity,
                                  double rem_shares, double time_rem) {
    (void)vol;
    spread_bps = clampd(spread_bps, 0.0, 10.0);
    toxicity = clampd(toxicity, 0.0, 1.0);
    rem_shares = clampd(rem_shares, 0.0, 1.0);
    time_rem = clampd(time_rem, 0.0, 1.0);

    if (time_rem < 0.2 && rem_shares > 0.1) return NEXUS_RL_AGGRESSIVE_MARKET;
    if (toxicity > 0.7) return NEXUS_RL_AGGRESSIVE_MARKET;
    if (spread_bps > 3.0 && time_rem > 0.5) return NEXUS_RL_PASSIVE_LIMIT;
    if (time_rem < 0.35 && rem_shares > 0.05) return NEXUS_RL_AGGRESSIVE_MARKET;
    return NEXUS_RL_PASSIVE_LIMIT;
}

nexus_rl_action_t nexus_rl_action_normalized(double spread_norm, double vol_norm,
                                              double toxicity, double rem_shares,
                                              double time_rem) {
    return nexus_rl_action(spread_norm * 10.0, vol_norm * 0.1, toxicity, rem_shares, time_rem);
}
