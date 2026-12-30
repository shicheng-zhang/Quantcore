#include "nexus/limit_order_book.h"

#include <float.h>
#include <math.h>

static double quantize_price(double p) {
    return round(p * 100.0) / 100.0;
}

/* Apply one event to one side. Levels are sorted best-first. */
static void apply_level(nexus_price_level_t *levels, size_t *n, bool is_bid, double price,
                        double quantity) {
    const double q = quantize_price(price);
    size_t pos = 0;
    while (pos < *n) {
        if (levels[pos].price == q) {
            if (quantity <= 0.0) {
                for (size_t i = pos; i + 1 < *n; ++i) levels[i] = levels[i + 1];
                (*n)--;
            } else {
                levels[pos].total_volume += quantity;
                levels[pos].is_active = true;
            }
            return;
        }
        const bool is_better = is_bid ? (q > levels[pos].price) : (q < levels[pos].price);
        if (is_better) break;
        ++pos;
    }
    if (quantity <= 0.0) return; /* cancel for a level that is not present */

    if (*n >= NEXUS_MAX_LEVELS_PER_SIDE) {
        if (pos >= NEXUS_MAX_LEVELS_PER_SIDE) return; /* worse than all full levels: drop */
        for (size_t i = NEXUS_MAX_LEVELS_PER_SIDE - 1; i > pos; --i) levels[i] = levels[i - 1];
        levels[pos] = (nexus_price_level_t){q, quantity, true};
        return;
    }
    for (size_t i = *n; i > pos; --i) levels[i] = levels[i - 1];
    levels[pos] = (nexus_price_level_t){q, quantity, true};
    (*n)++;
}

void nexus_lob_reset(nexus_lob_t *lob) {
    if (lob == NULL) return;
    lob->n_bids = 0;
    lob->n_asks = 0;
}

void nexus_lob_update(nexus_lob_t *lob, const nexus_event_t *ev) {
    if (lob == NULL || ev == NULL) return;
    if (!isfinite(ev->price) || ev->price <= 0.0) return;
    if (ev->side == NEXUS_SIDE_BUY) {
        apply_level(lob->bids, &lob->n_bids, true, ev->price, ev->quantity);
    } else {
        apply_level(lob->asks, &lob->n_asks, false, ev->price, ev->quantity);
    }
}

double nexus_lob_best_bid(const nexus_lob_t *lob) {
    return (lob == NULL || lob->n_bids == 0) ? 0.0 : lob->bids[0].price;
}

double nexus_lob_best_ask(const nexus_lob_t *lob) {
    return (lob == NULL || lob->n_asks == 0) ? DBL_MAX : lob->asks[0].price;
}

double nexus_lob_spread_bps(const nexus_lob_t *lob) {
    if (lob == NULL || lob->n_bids == 0 || lob->n_asks == 0) return 0.0;
    const double bid = lob->bids[0].price;
    const double ask = lob->asks[0].price;
    if (bid <= 0.0 || ask <= bid) return 0.0;
    return ((ask - bid) / bid) * 10000.0;
}

size_t nexus_lob_bid_levels(const nexus_lob_t *lob) {
    return lob == NULL ? 0 : lob->n_bids;
}

size_t nexus_lob_ask_levels(const nexus_lob_t *lob) {
    return lob == NULL ? 0 : lob->n_asks;
}
