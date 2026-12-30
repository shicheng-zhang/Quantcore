/* Shared plain structs for the QuantCore C core. */
#ifndef QUANTCORE_TYPES_H
#define QUANTCORE_TYPES_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define QC_MAX_SYMBOL 16
#define QC_MAX_VP_BINS 64

typedef enum {
    QC_SIDE_BUY = 0,
    QC_SIDE_SELL = 1
} qc_side_t;

typedef enum {
    QC_ORDER_MARKET = 0,
    QC_ORDER_LIMIT = 1,
    QC_ORDER_STOP = 2
} qc_order_type_t;

typedef struct {
    char symbol[QC_MAX_SYMBOL];
    int64_t timestamp_ns;
    double price;
    double volume;
} qc_tick_t;

typedef struct {
    int64_t timestamp_ns;
    double open, high, low, close, volume;
} qc_bar_t;

/* A MARKET order has has_limit_price = false; the caller passes the mark price
 * to the risk check as reference_price. */
typedef struct {
    uint64_t id;
    char symbol[QC_MAX_SYMBOL];
    qc_side_t side;
    qc_order_type_t type;
    double quantity;
    bool has_limit_price;
    double limit_price;
} qc_order_t;

typedef struct {
    char symbol[QC_MAX_SYMBOL];
    double quantity, average_cost, unrealized_pnl;
    int64_t entry_time_ns;
} qc_position_t;

/* positions may be NULL when n_positions is 0. */
typedef struct {
    int64_t timestamp_ns;
    double total_equity, cash, daily_pnl, drawdown_pct;
    const qc_position_t *positions;
    size_t n_positions;
} qc_portfolio_t;

typedef struct {
    double price, volume;
    bool is_poc, in_value_area;
} qc_vp_level_t;

typedef struct {
    double poc, vah, val;
    qc_vp_level_t levels[QC_MAX_VP_BINS];
    size_t n_levels;
} qc_volume_profile_t;

#endif /* QUANTCORE_TYPES_H */
