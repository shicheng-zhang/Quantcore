/* Price-keyed limit order book (port of nexus/include/limit_order_book.h).
 *
 * Levels are kept sorted best-first in fixed arrays: bids descending
 * (index 0 is the best bid), asks ascending (index 0 is the best ask).
 * Prices are quantized to 1 cent, a zero quantity cancels the level, and each
 * side keeps at most 1024 levels (the worst level is dropped first).
 */
#ifndef NEXUS_LIMIT_ORDER_BOOK_H
#define NEXUS_LIMIT_ORDER_BOOK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define NEXUS_MAX_LEVELS_PER_SIDE 1024
#define NEXUS_SYMBOL_SIZE 16

typedef enum {
    NEXUS_SIDE_BUY = 0,
    NEXUS_SIDE_SELL = 1
} nexus_side_t;

typedef enum {
    NEXUS_EVENT_ORDER_BOOK_UPDATE = 0,
    NEXUS_EVENT_NEW_ORDER_REQUEST = 1,
    NEXUS_EVENT_ORDER_FILL = 2,
    NEXUS_EVENT_ALPHA_SIGNAL = 3
} nexus_event_type_t;

typedef struct {
    nexus_event_type_t type;
    uint64_t timestamp_ns;
    uint64_t order_id;
    char symbol[NEXUS_SYMBOL_SIZE];
    nexus_side_t side;
    double price;
    double quantity;
} nexus_event_t;

typedef struct {
    double price;
    double total_volume;
    bool is_active;
} nexus_price_level_t;

typedef struct {
    nexus_price_level_t bids[NEXUS_MAX_LEVELS_PER_SIDE];
    size_t n_bids;
    nexus_price_level_t asks[NEXUS_MAX_LEVELS_PER_SIDE];
    size_t n_asks;
} nexus_lob_t;

void nexus_lob_reset(nexus_lob_t *lob);
void nexus_lob_update(nexus_lob_t *lob, const nexus_event_t *ev);
double nexus_lob_best_bid(const nexus_lob_t *lob);
double nexus_lob_best_ask(const nexus_lob_t *lob);
double nexus_lob_spread_bps(const nexus_lob_t *lob);
size_t nexus_lob_bid_levels(const nexus_lob_t *lob);
size_t nexus_lob_ask_levels(const nexus_lob_t *lob);

#endif /* NEXUS_LIMIT_ORDER_BOOK_H */
