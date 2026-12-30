/* GhostExchange: Almgren-Chriss execution simulator with child slicing,
 * queue position, partial fills and permanent impact. */
#include "nexus/engine_sim.h"
#include "nexus/rng.h"

#include <math.h>
#include <string.h>

void nexus_ghost_init(nexus_ghost_exchange_t *ghost, uint64_t seed) {
    if (ghost == NULL) return;
    memset(ghost, 0, sizeof(*ghost));
    atomic_init(&ghost->reality.is_active, false);
    atomic_init(&ghost->reality.target_shares, 0);
    atomic_init(&ghost->reality.filled_shares, 0);
    atomic_init(&ghost->reality.theoretical_price, 0.0);
    atomic_init(&ghost->reality.actual_avg_price, 0.0);
    atomic_init(&ghost->reality.total_slippage_usd, 0.0);
    atomic_init(&ghost->reality.queue_ahead, 0);
    atomic_init(&ghost->reality.partial_fills, 0);
    atomic_init(&ghost->reality.current_market_price, 0.0);
    atomic_init(&ghost->reality.avg_daily_volume, 50000.0);
    ghost->rng_state = seed != 0 ? seed : 0x9E3779B97F4A7C15ULL;
}

void nexus_ghost_simulate_execution(nexus_ghost_exchange_t *ghost, uint64_t shares,
                                    double base_price, double volatility, nexus_side_t side) {
    if (ghost == NULL || shares == 0) return;
    nexus_execution_reality_t *r = &ghost->reality;
    atomic_store(&r->is_active, true);
    atomic_store(&r->target_shares, shares);
    atomic_store(&r->filled_shares, 0);
    atomic_store(&r->theoretical_price, base_price);
    atomic_store(&r->actual_avg_price, 0.0);
    atomic_store(&r->total_slippage_usd, 0.0);
    atomic_store(&r->partial_fills, 0);

    double cumulative_cost = 0.0;
    uint64_t remaining = shares;
    const uint64_t child_size = shares / 50 > 100 ? shares / 50 : 100;

    while (remaining > 0 && atomic_load(&r->is_active)) {
        const uint64_t current_child = child_size < remaining ? child_size : remaining;
        const int queue_pos = (int)(((double)current_child / 1000.0) * (1.0 + volatility * 10.0));
        atomic_store(&r->queue_ahead, queue_pos);

        uint64_t filled_this_tick =
            (uint64_t)((double)current_child * (0.1 + nexus_rng_uniform(&ghost->rng_state) * 0.4));
        if (filled_this_tick == 0) filled_this_tick = 1;
        if (filled_this_tick > remaining) filled_this_tick = remaining;

        const double eta = 0.15;
        const double avg_vol = atomic_load(&r->avg_daily_volume);
        double slip_bps = eta * volatility * sqrt((double)current_child / avg_vol) * 10000.0;
        double slip_price = base_price * (slip_bps / 10000.0);
        slip_price += (nexus_rng_uniform(&ghost->rng_state) - 0.5) * base_price * volatility * 0.5;
        if (slip_price < 0.0) slip_price = 0.0;
        const double fill_price =
            side == NEXUS_SIDE_BUY ? base_price + slip_price : base_price - slip_price;

        cumulative_cost += fill_price * (double)filled_this_tick;
        const uint64_t total_filled = atomic_load(&r->filled_shares) + filled_this_tick;
        atomic_store(&r->filled_shares, total_filled);
        const double avg_price = cumulative_cost / (double)total_filled;
        atomic_store(&r->actual_avg_price, avg_price);
        atomic_store(&r->total_slippage_usd,
                     fabs(avg_price - atomic_load(&r->theoretical_price)) * (double)total_filled);
        atomic_fetch_add(&r->partial_fills, 1);

        remaining -= filled_this_tick;
        base_price += side == NEXUS_SIDE_BUY ? slip_price * 0.1 : -slip_price * 0.1;
        atomic_store(&r->current_market_price, base_price);
    }
    atomic_store(&r->queue_ahead, 0);
    atomic_store(&r->is_active, false);
}

void nexus_ghost_abort(nexus_ghost_exchange_t *ghost) {
    if (ghost == NULL) return;
    atomic_store(&ghost->reality.is_active, false);
}
