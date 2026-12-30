/* Engine simulation components (ports of nexus/include/microstructure_sim.h,
 * ghost_exchange.h, institutional_ops.h, rl_policy.h). */
#ifndef NEXUS_ENGINE_SIM_H
#define NEXUS_ENGINE_SIM_H

#include "limit_order_book.h"
#include "spsc_queue.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* ---------- MicrostructureSim ---------- */

typedef struct {
    double adverse_selection_rate;
    double avg_temp_impact;
    double avg_perm_impact;
    double latency_jitter_mean;
    double latency_jitter_std;
} nexus_sim_metrics_t;

typedef struct {
    uint64_t rng_state;
    nexus_sim_metrics_t metrics;
} nexus_micro_sim_t;

void nexus_micro_init(nexus_micro_sim_t *sim, uint64_t seed);
/* Injects stochastic order events into the queue. Returns the number of
 * events generated (or attempted when the queue is full). */
int nexus_micro_generate_orders(nexus_micro_sim_t *sim, double volatility, double base_mid_price,
                                nexus_spsc_queue_t *queue);
/* Almgren-Chriss impact with a temporary + permanent split; returns fill price. */
double nexus_micro_simulate_fill(nexus_micro_sim_t *sim, uint64_t order_id,
                                 double requested_price, double qty, nexus_side_t side,
                                 double current_mid, double vol);
/* Draws a latency jitter sample, records it, and returns the delay in ns. */
double nexus_micro_apply_jitter(nexus_micro_sim_t *sim);

/* ---------- GhostExchange ---------- */

typedef struct {
    atomic_bool is_active;
    atomic_uint_fast64_t target_shares;
    atomic_uint_fast64_t filled_shares;
    _Atomic double theoretical_price;
    _Atomic double actual_avg_price;
    _Atomic double total_slippage_usd;
    atomic_int queue_ahead;
    atomic_int partial_fills;
    _Atomic double current_market_price;
    _Atomic double avg_daily_volume;
} nexus_execution_reality_t;

typedef struct {
    nexus_execution_reality_t reality;
    uint64_t rng_state;
} nexus_ghost_exchange_t;

void nexus_ghost_init(nexus_ghost_exchange_t *ghost, uint64_t seed);
void nexus_ghost_simulate_execution(nexus_ghost_exchange_t *ghost, uint64_t shares,
                                    double base_price, double volatility, nexus_side_t side);
void nexus_ghost_abort(nexus_ghost_exchange_t *ghost);

/* ---------- InstitutionalOps (kill switch + SOR) ---------- */

typedef struct {
    atomic_bool kill_switch;
    atomic_uint_fast64_t halt_timestamp;
    atomic_bool regulatory_halt;
    atomic_uint_fast64_t lit_venue_fills;
    atomic_uint_fast64_t dark_pool_fills;
    atomic_uint_fast64_t spoofing_flags;
    _Atomic double dark_pool_improvement_bps;
    double dark_pct;
    uint64_t rng_state;
    pthread_mutex_t mutex;
    char halt_reason[64];
} nexus_institutional_ops_t;

/* dark_pct_default is used when QUANTCORE_DARK_PCT is unset or invalid. */
void nexus_ops_init(nexus_institutional_ops_t *ops, double dark_pct_default);
void nexus_ops_destroy(nexus_institutional_ops_t *ops);
double nexus_ops_dark_pct(const nexus_institutional_ops_t *ops);
void nexus_ops_route_order(nexus_institutional_ops_t *ops, uint64_t qty, double price);
/* Returns 1 when a surveillance halt flag was found and consumed. */
int nexus_ops_check_surveillance(nexus_institutional_ops_t *ops, const char *flag_path);
void nexus_ops_manual_kill(nexus_institutional_ops_t *ops, const char *reason);
void nexus_ops_reset(nexus_institutional_ops_t *ops);
void nexus_ops_halt_reason(const nexus_institutional_ops_t *ops, char *out, size_t cap);

/* ---------- RL heuristic policy ---------- */

typedef enum {
    NEXUS_RL_AGGRESSIVE_MARKET = 0,
    NEXUS_RL_PASSIVE_LIMIT = 1,
    NEXUS_RL_WAIT = 2
} nexus_rl_action_t;

nexus_rl_action_t nexus_rl_action(double spread_bps, double vol, double toxicity,
                                  double rem_shares, double time_rem);
nexus_rl_action_t nexus_rl_action_normalized(double spread_norm, double vol_norm,
                                              double toxicity, double rem_shares,
                                              double time_rem);

#endif /* NEXUS_ENGINE_SIM_H */
