/* MicrostructureSim: order-generation and Almgren-Chriss fill impact. */
#include "nexus/engine_sim.h"
#include "nexus/rng.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

static uint64_t now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

void nexus_micro_init(nexus_micro_sim_t *sim, uint64_t seed) {
    if (sim == NULL) return;
    memset(sim, 0, sizeof(*sim));
    sim->rng_state = seed != 0 ? seed : 0x2545F4914F6CDD1DULL;
}

int nexus_micro_generate_orders(nexus_micro_sim_t *sim, double volatility, double base_mid_price,
                                nexus_spsc_queue_t *queue) {
    if (sim == NULL || queue == NULL) return 0;
    const double intensity = 500.0 * (1.0 + volatility * 10.0);
    int count = 0;
    if (intensity > 40.0) {
        const double approx = intensity + sqrt(intensity) * nexus_rng_normal(&sim->rng_state);
        count = approx > 0.0 ? (int)(approx + 0.5) : 0;
    } else {
        const double limit = exp(-intensity);
        double p = 1.0;
        do {
            ++count;
            p *= nexus_rng_uniform(&sim->rng_state);
        } while (p > limit);
        --count;
    }
    int pushed = 0;
    for (int i = 0; i < count; ++i) {
        nexus_event_t ev;
        memset(&ev, 0, sizeof(ev));
        ev.type = NEXUS_EVENT_ORDER_BOOK_UPDATE;
        ev.timestamp_ns = now_ns();
        snprintf(ev.symbol, sizeof(ev.symbol), "BTCUSDT");
        const double r = nexus_rng_uniform(&sim->rng_state);
        if (r < 0.6) {
            ev.side = nexus_rng_uniform(&sim->rng_state) > 0.5 ? NEXUS_SIDE_BUY : NEXUS_SIDE_SELL;
            const double offset = nexus_rng_uniform(&sim->rng_state) * 0.05 * volatility;
            ev.price = base_mid_price + (ev.side == NEXUS_SIDE_BUY ? -offset : offset);
            ev.quantity = 100.0 + nexus_rng_uniform(&sim->rng_state) * 900.0;
        } else if (r < 0.9) {
            ev.type = NEXUS_EVENT_NEW_ORDER_REQUEST; /* cancel signal */
            ev.side = nexus_rng_uniform(&sim->rng_state) > 0.5 ? NEXUS_SIDE_BUY : NEXUS_SIDE_SELL;
            ev.price = base_mid_price + (nexus_rng_uniform(&sim->rng_state) - 0.5) * 0.1;
            ev.quantity = 0.0;
        } else {
            ev.side = nexus_rng_uniform(&sim->rng_state) > 0.5 ? NEXUS_SIDE_BUY : NEXUS_SIDE_SELL;
            ev.price = base_mid_price;
            ev.quantity = 50.0 + nexus_rng_uniform(&sim->rng_state) * 450.0;
        }
        if (nexus_queue_push(queue, &ev)) ++pushed;
        else break;
    }
    return pushed;
}

double nexus_micro_simulate_fill(nexus_micro_sim_t *sim, uint64_t order_id,
                                 double requested_price, double qty, nexus_side_t side,
                                 double current_mid, double vol) {
    (void)order_id;
    (void)requested_price;
    if (sim == NULL) return current_mid;
    const double ETA = 0.15;
    const double ADV = 50000.0;
    double temp_impact = 0.0, perm_impact = 0.0;
    if (qty > 0.0 && vol > 0.0) {
        double slip_bps = ETA * vol * sqrt(qty / ADV) * 10000.0;
        if (slip_bps < 0.5) slip_bps = 0.5;
        if (slip_bps > 50.0) slip_bps = 50.0;
        temp_impact = (slip_bps / 10000.0) * current_mid;
        perm_impact = temp_impact * 0.1;
    }
    const double fill_price = current_mid + (side == NEXUS_SIDE_BUY ? temp_impact : -temp_impact);
    sim->metrics.avg_temp_impact = temp_impact;
    sim->metrics.avg_perm_impact = perm_impact;
    const double future_drift =
        (nexus_rng_uniform(&sim->rng_state) - 0.5) * 0.02 * vol * current_mid;
    if ((side == NEXUS_SIDE_BUY && future_drift < 0.0) ||
        (side == NEXUS_SIDE_SELL && future_drift > 0.0)) {
        sim->metrics.adverse_selection_rate += 1.0;
    }
    return fill_price;
}

double nexus_micro_apply_jitter(nexus_micro_sim_t *sim) {
    if (sim == NULL) return 0.0;
    double delay_ns = 200.0 + 50.0 * nexus_rng_normal(&sim->rng_state);
    if (delay_ns < 0.0) delay_ns = 0.0;
    sim->metrics.latency_jitter_mean = delay_ns;
    return delay_ns;
}
