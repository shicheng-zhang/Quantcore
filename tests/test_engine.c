/* Tests for Phase 4 Nexus engine modules: SPSC queue, microstructure sim,
 * GhostExchange, InstitutionalOps, RL heuristic, HiveMind mmap bridge, and a
 * short end-to-end engine run. */
#include "nexus/audit_ledger.h"
#include "nexus/engine_main.h"
#include "nexus/engine_sim.h"
#include "nexus/hivemind.h"
#include "nexus/shared_bridge.h"
#include "nexus/spsc_queue.h"

#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int g_checks = 0;
static int g_failures = 0;

#define CHECK(cond)                                                                \
    do {                                                                           \
        ++g_checks;                                                                \
        if (!(cond)) {                                                             \
            fprintf(stderr, "FAILED: %s\n  at %s:%d\n", #cond, __FILE__, __LINE__); \
            ++g_failures;                                                          \
        }                                                                          \
    } while (0)

#define CHECK_NEAR(a, b, tol)                                                      \
    do {                                                                           \
        ++g_checks;                                                                \
        const double _a = (double)(a);                                             \
        const double _b = (double)(b);                                             \
        if (!(fabs(_a - _b) <= (tol))) {                                           \
            fprintf(stderr, "FAILED: |%.12g - %.12g| > %g\n  at %s:%d\n", _a, _b,  \
                    (double)(tol), __FILE__, __LINE__);                            \
            ++g_failures;                                                          \
        }                                                                          \
    } while (0)

static nexus_event_t make_event(uint64_t id, double price) {
    nexus_event_t ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = NEXUS_EVENT_ORDER_BOOK_UPDATE;
    ev.timestamp_ns = id * 1000;
    ev.order_id = id;
    snprintf(ev.symbol, sizeof(ev.symbol), "BTCUSDT");
    ev.side = NEXUS_SIDE_BUY;
    ev.price = price;
    ev.quantity = 1.0;
    return ev;
}

static void test_queue(void) {
    nexus_spsc_queue_t q;
    CHECK(nexus_queue_init(&q, 3) == -1);  /* not a power of two */
    CHECK(nexus_queue_init(&q, 1) == -1);
    CHECK(nexus_queue_init(&q, 4) == 0);
    CHECK(nexus_queue_capacity(&q) == 4);
    CHECK(nexus_queue_size(&q) == 0);
    nexus_event_t ev;
    CHECK(!nexus_queue_pop(&q, &ev));
    for (uint64_t i = 1; i <= 3; ++i) {
        nexus_event_t in = make_event(i, 100.0 + (double)i);
        CHECK(nexus_queue_push(&q, &in));
    }
    CHECK(nexus_queue_size(&q) == 3);
    nexus_event_t full = make_event(99, 1.0);
    CHECK(!nexus_queue_push(&q, &full)); /* full: capacity - 1 usable */
    for (uint64_t i = 1; i <= 3; ++i) {
        CHECK(nexus_queue_pop(&q, &ev));
        CHECK(ev.order_id == i);
        CHECK_NEAR(ev.price, 100.0 + (double)i, 1e-12);
    }
    CHECK(!nexus_queue_pop(&q, &ev));
    CHECK(nexus_queue_size(&q) == 0);
    for (int round = 0; round < 100; ++round) {
        nexus_event_t in = make_event((uint64_t)round + 10, 50.0);
        CHECK(nexus_queue_push(&q, &in));
        CHECK(nexus_queue_pop(&q, &ev));
        CHECK(ev.order_id == (uint64_t)round + 10);
    }
    nexus_queue_destroy(&q);
}

typedef struct {
    nexus_spsc_queue_t *q;
    int count;
    int base;
} producer_arg_t;

static void *producer_fn(void *arg) {
    producer_arg_t *p = (producer_arg_t *)arg;
    for (int i = 0; i < p->count; ++i) {
        nexus_event_t ev = make_event((uint64_t)(p->base + i), 100.0);
        while (!nexus_queue_push(p->q, &ev)) usleep(50);
    }
    return NULL;
}

static void test_queue_threads(void) {
    nexus_spsc_queue_t q;
    CHECK(nexus_queue_init(&q, 32) == 0);
    producer_arg_t a = {&q, 300, 1000};
    producer_arg_t b = {&q, 300, 5000};
    pthread_t t1, t2;
    CHECK(pthread_create(&t1, NULL, producer_fn, &a) == 0);
    CHECK(pthread_create(&t2, NULL, producer_fn, &b) == 0);
    int got = 0;
    int seen_low = 0, seen_high = 0;
    while (got < 600) {
        nexus_event_t ev;
        if (nexus_queue_pop(&q, &ev)) {
            ++got;
            if (ev.order_id >= 1000 && ev.order_id < 1300) ++seen_low;
            if (ev.order_id >= 5000 && ev.order_id < 5300) ++seen_high;
        } else {
            usleep(50);
        }
    }
    pthread_join(t1, NULL);
    pthread_join(t2, NULL);
    CHECK(seen_low == 300);
    CHECK(seen_high == 300);
    CHECK(nexus_queue_size(&q) == 0);
    nexus_queue_destroy(&q);
}

static void test_microstructure(void) {
    nexus_spsc_queue_t q;
    CHECK(nexus_queue_init(&q, 4096) == 0);
    nexus_micro_sim_t sim;
    nexus_micro_init(&sim, 123);
    const int generated = nexus_micro_generate_orders(&sim, 0.02, 100.0, &q);
    CHECK(generated > 0);
    CHECK(nexus_queue_size(&q) == (size_t)generated);
    int count = 0, bad_price = 0, limit_adds = 0, cancels = 0, markets = 0;
    nexus_event_t ev;
    while (nexus_queue_pop(&q, &ev)) {
        ++count;
        if (ev.type == NEXUS_EVENT_ORDER_BOOK_UPDATE) ++limit_adds;
        else if (ev.type == NEXUS_EVENT_NEW_ORDER_REQUEST) ++cancels;
        if (ev.price < 99.8 || ev.price > 100.2) ++bad_price;
        if (ev.side != NEXUS_SIDE_BUY && ev.side != NEXUS_SIDE_SELL) ++bad_price;
    }
    markets = generated - limit_adds - cancels;
    CHECK(count == generated);
    CHECK(bad_price == 0);
    CHECK(limit_adds > 0);
    CHECK(cancels >= 0 && markets >= 0);
    CHECK(limit_adds + cancels + markets == generated);
    CHECK(strcmp(ev.symbol, "BTCUSDT") == 0);
    CHECK(nexus_queue_size(&q) == 0);

    const double jitter = nexus_micro_apply_jitter(&sim);
    CHECK(jitter >= 0.0);
    CHECK_NEAR(sim.metrics.latency_jitter_mean, jitter, 1e-12);

    /* Fill impact: slip_bps = 0.15 * 0.02 * sqrt(1000 / 50000) * 10000 = 4.24264 */
    sim.metrics.adverse_selection_rate = 0.0;
    const double buy_fill = nexus_micro_simulate_fill(&sim, 1, 100.0, 1000.0, NEXUS_SIDE_BUY, 100.0, 0.02);
    const double expected_temp = 0.15 * 0.02 * sqrt(1000.0 / 50000.0) * 10000.0 / 10000.0 * 100.0;
    CHECK_NEAR(buy_fill, 100.0 + expected_temp, 1e-9);
    CHECK_NEAR(sim.metrics.avg_temp_impact, expected_temp, 1e-9);
    CHECK_NEAR(sim.metrics.avg_perm_impact, expected_temp * 0.1, 1e-9);
    const double sell_fill = nexus_micro_simulate_fill(&sim, 2, 100.0, 1000.0, NEXUS_SIDE_SELL, 100.0, 0.02);
    CHECK_NEAR(sell_fill, 100.0 - expected_temp, 1e-9);

    /* Zero quantity: no impact. */
    const double flat = nexus_micro_simulate_fill(&sim, 3, 100.0, 0.0, NEXUS_SIDE_BUY, 100.0, 0.02);
    CHECK_NEAR(flat, 100.0, 1e-12);
    CHECK_NEAR(sim.metrics.avg_temp_impact, 0.0, 1e-12);

    /* Clamps: low 0.5 bps, high 50 bps. */
    const double low = nexus_micro_simulate_fill(&sim, 4, 100.0, 1.0, NEXUS_SIDE_BUY, 100.0, 0.001);
    CHECK_NEAR(low, 100.005, 1e-9);
    const double high = nexus_micro_simulate_fill(&sim, 5, 100.0, 50000.0, NEXUS_SIDE_BUY, 100.0, 1.0);
    CHECK_NEAR(high, 100.5, 1e-9);
    CHECK(sim.metrics.adverse_selection_rate >= 0.0);
    nexus_queue_destroy(&q);
}

static void test_ghost_exchange(void) {
    nexus_ghost_exchange_t ghost;
    nexus_ghost_init(&ghost, 77);
    CHECK_NEAR(atomic_load(&ghost.reality.avg_daily_volume), 50000.0, 1e-12);
    CHECK(!atomic_load(&ghost.reality.is_active));

    nexus_ghost_simulate_execution(&ghost, 5000, 100.0, 0.02, NEXUS_SIDE_BUY);
    CHECK(!atomic_load(&ghost.reality.is_active));
    CHECK(atomic_load(&ghost.reality.target_shares) == 5000);
    CHECK(atomic_load(&ghost.reality.filled_shares) == 5000);
    CHECK_NEAR(atomic_load(&ghost.reality.theoretical_price), 100.0, 1e-12);
    CHECK(atomic_load(&ghost.reality.actual_avg_price) > 100.0);
    CHECK(atomic_load(&ghost.reality.total_slippage_usd) > 0.0);
    CHECK(atomic_load(&ghost.reality.partial_fills) > 0);
    CHECK(atomic_load(&ghost.reality.queue_ahead) == 0);
    CHECK(atomic_load(&ghost.reality.current_market_price) >= 100.0);
    const double avg = atomic_load(&ghost.reality.actual_avg_price);
    const double slip = atomic_load(&ghost.reality.total_slippage_usd);
    CHECK_NEAR(slip, (avg - 100.0) * 5000.0, 1e-6);

    /* Sell side moves the market down relative to entry. */
    nexus_ghost_exchange_t sell;
    nexus_ghost_init(&sell, 78);
    nexus_ghost_simulate_execution(&sell, 2000, 100.0, 0.02, NEXUS_SIDE_SELL);
    CHECK(atomic_load(&sell.reality.filled_shares) == 2000);
    CHECK(atomic_load(&sell.reality.actual_avg_price) < 100.0);
    CHECK(atomic_load(&sell.reality.current_market_price) <= 100.0);

    /* Abort stops an active run (0 shares is a no-op). */
    atomic_store(&ghost.reality.is_active, true);
    nexus_ghost_abort(&ghost);
    CHECK(!atomic_load(&ghost.reality.is_active));
    const uint64_t before = atomic_load(&ghost.reality.filled_shares);
    nexus_ghost_simulate_execution(&ghost, 0, 100.0, 0.02, NEXUS_SIDE_BUY);
    CHECK(atomic_load(&ghost.reality.filled_shares) == before);
}

static void test_institutional_ops(void) {
    unsetenv("QUANTCORE_DARK_PCT");
    nexus_institutional_ops_t ops;
    nexus_ops_init(&ops, 0.30);
    CHECK_NEAR(nexus_ops_dark_pct(&ops), 0.30, 1e-12);
    CHECK(!atomic_load(&ops.kill_switch));
    nexus_ops_route_order(&ops, 1000, 50.0);
    CHECK(atomic_load(&ops.lit_venue_fills) == 700);
    CHECK(atomic_load(&ops.dark_pool_fills) == 300);
    const double improvement = atomic_load(&ops.dark_pool_improvement_bps);
    CHECK(improvement >= 0.5 && improvement <= 2.0);
    nexus_ops_destroy(&ops);

    setenv("QUANTCORE_DARK_PCT", "0.6", 1);
    nexus_ops_init(&ops, 0.30);
    CHECK_NEAR(nexus_ops_dark_pct(&ops), 0.60, 1e-12);
    nexus_ops_route_order(&ops, 100, 50.0);
    CHECK(atomic_load(&ops.lit_venue_fills) == 40);
    CHECK(atomic_load(&ops.dark_pool_fills) == 60);
    nexus_ops_destroy(&ops);

    setenv("QUANTCORE_DARK_PCT", "nonsense", 1);
    nexus_ops_init(&ops, 0.25);
    CHECK_NEAR(nexus_ops_dark_pct(&ops), 0.25, 1e-12);
    nexus_ops_destroy(&ops);
    setenv("QUANTCORE_DARK_PCT", "1.5", 1);
    nexus_ops_init(&ops, 0.25);
    CHECK_NEAR(nexus_ops_dark_pct(&ops), 0.25, 1e-12);
    nexus_ops_destroy(&ops);
    unsetenv("QUANTCORE_DARK_PCT");

    nexus_ops_init(&ops, 0.30);
    nexus_ops_manual_kill(&ops, "TEST_KILL");
    CHECK(atomic_load(&ops.kill_switch));
    char reason[64];
    nexus_ops_halt_reason(&ops, reason, sizeof(reason));
    CHECK(strcmp(reason, "TEST_KILL") == 0);
    nexus_ops_route_order(&ops, 1000, 50.0);
    CHECK(atomic_load(&ops.lit_venue_fills) == 0);
    CHECK(atomic_load(&ops.dark_pool_fills) == 0);
    nexus_ops_reset(&ops);
    CHECK(!atomic_load(&ops.kill_switch));
    CHECK(!atomic_load(&ops.regulatory_halt));
    nexus_ops_halt_reason(&ops, reason, sizeof(reason));
    CHECK(strcmp(reason, "NOMINAL") == 0);
    CHECK(atomic_load(&ops.spoofing_flags) == 1);

    /* Surveillance flag is consumed once and triggers a regulatory halt. */
    const char *flag = "build/engine_tmp/halt.flag";
    mkdir("build/engine_tmp", 0755);
    FILE *f = fopen(flag, "w");
    CHECK(f != NULL);
    if (f != NULL) {
        fputs("SPOOF", f);
        fclose(f);
    }
    CHECK(nexus_ops_check_surveillance(&ops, flag) == 1);
    CHECK(atomic_load(&ops.kill_switch));
    CHECK(atomic_load(&ops.regulatory_halt));
    nexus_ops_halt_reason(&ops, reason, sizeof(reason));
    CHECK(strstr(reason, "SPOOFING_DETECTED") != NULL);
    CHECK(access(flag, F_OK) != 0);
    CHECK(nexus_ops_check_surveillance(&ops, flag) == 0);
    nexus_ops_reset(&ops);
    CHECK(nexus_ops_check_surveillance(&ops, flag) == 0);
    CHECK(!atomic_load(&ops.kill_switch));
    nexus_ops_destroy(&ops);
}

static void test_rl_policy(void) {
    CHECK(nexus_rl_action(1.0, 0.2, 0.1, 0.5, 0.1) == NEXUS_RL_AGGRESSIVE_MARKET);
    CHECK(nexus_rl_action(2.0, 0.2, 0.8, 0.5, 0.9) == NEXUS_RL_AGGRESSIVE_MARKET);
    CHECK(nexus_rl_action(4.0, 0.2, 0.1, 0.0, 0.9) == NEXUS_RL_PASSIVE_LIMIT);
    CHECK(nexus_rl_action(1.0, 0.2, 0.1, 0.0, 0.9) == NEXUS_RL_PASSIVE_LIMIT);
    CHECK(nexus_rl_action(1.0, 0.2, 0.1, 0.5, 0.3) == NEXUS_RL_AGGRESSIVE_MARKET);
    CHECK(nexus_rl_action(1.0, 0.2, 0.7, 0.5, 0.9) == NEXUS_RL_PASSIVE_LIMIT);
    CHECK(nexus_rl_action(100.0, 0.2, 0.1, 0.0, 0.9) == NEXUS_RL_PASSIVE_LIMIT);
    CHECK(nexus_rl_action_normalized(0.4, 2.0, 0.1, 0.0, 0.9) == NEXUS_RL_PASSIVE_LIMIT);
    CHECK(nexus_rl_action_normalized(0.4, 2.0, 0.1, 0.5, 0.15) == NEXUS_RL_AGGRESSIVE_MARKET);
}

static void test_hivemind_bridge(void) {
    CHECK(sizeof(HiveMindState) == 605);
    CHECK(__builtin_offsetof(HiveMindState, sequence) == 0);
    CHECK(__builtin_offsetof(HiveMindState, py_timestamp) == 8);
    CHECK(__builtin_offsetof(HiveMindState, num_assets) == 16);
    CHECK(__builtin_offsetof(HiveMindState, symbols) == 20);
    CHECK(__builtin_offsetof(HiveMindState, target_weights) == 340);
    CHECK(__builtin_offsetof(HiveMindState, regime_vol) == 500);
    CHECK(__builtin_offsetof(HiveMindState, statarb_signal) == 508);
    CHECK(__builtin_offsetof(HiveMindState, statarb_hedge_ratio) == 509);
    CHECK(__builtin_offsetof(HiveMindState, statarb_spread_z) == 517);
    CHECK(__builtin_offsetof(HiveMindState, statarb_pair_s1) == 525);
    CHECK(__builtin_offsetof(HiveMindState, statarb_pair_s2) == 541);
    CHECK(__builtin_offsetof(HiveMindState, cpp_timestamp) == 557);
    CHECK(__builtin_offsetof(HiveMindState, portfolio_value) == 565);
    CHECK(__builtin_offsetof(HiveMindState, total_slippage) == 573);
    CHECK(__builtin_offsetof(HiveMindState, realized_pnl) == 581);
    CHECK(__builtin_offsetof(HiveMindState, orders_sent) == 589);
    CHECK(__builtin_offsetof(HiveMindState, orders_filled) == 593);
    CHECK(__builtin_offsetof(HiveMindState, simulated_pnl) == 597);

    mkdir("build/engine_tmp", 0755);
    const char *path = "build/engine_tmp/hive.dat";
    unlink(path);
    nexus_hivemind_t hm;
    CHECK(nexus_hivemind_open(&hm, path) == 0);
    const char *syms[2] = {"SPY", "QQQ"};
    const double w[2] = {0.55, 0.45};
    CHECK(nexus_hivemind_publish_weights(&hm, 111, 2, syms, w, 0.04) == 0);
    HiveMindState st;
    nexus_hivemind_read(&hm, &st);
    CHECK(st.sequence == 1);
    CHECK(st.py_timestamp == 111);
    CHECK(st.num_assets == 2);
    CHECK(strcmp(st.symbols[0], "SPY") == 0);
    CHECK(strcmp(st.symbols[1], "QQQ") == 0);
    CHECK_NEAR(st.target_weights[0], 0.55, 1e-12);
    CHECK_NEAR(st.target_weights[1], 0.45, 1e-12);
    CHECK_NEAR(st.target_weights[2], 0.0, 1e-12);
    CHECK_NEAR(st.regime_vol, 0.04, 1e-12);
    CHECK(nexus_hivemind_publish_weights(&hm, 222, 1, syms, w, 0.05) == 0);
    nexus_hivemind_read(&hm, &st);
    CHECK(st.sequence == 2);
    CHECK(st.num_assets == 1);
    CHECK_NEAR(st.target_weights[1], 0.0, 1e-12);

    nexus_hivemind_add_slippage(&hm, 12.5, 2);
    nexus_hivemind_add_simulated_pnl(&hm, 7.5, 2);
    nexus_hivemind_set_portfolio_value(&hm, 99999.5);
    nexus_hivemind_read(&hm, &st);
    CHECK_NEAR(st.total_slippage, 12.5, 1e-12);
    CHECK_NEAR(st.realized_pnl, -12.5, 1e-12);
    CHECK(st.orders_sent == 4);
    CHECK(st.orders_filled == 4);
    CHECK_NEAR(st.simulated_pnl, 7.5, 1e-12);
    CHECK_NEAR(st.portfolio_value, 99999.5, 1e-12);
    CHECK(st.cpp_timestamp > 0);
    nexus_hivemind_close(&hm);

    /* Reopen: the shared file keeps its state. */
    CHECK(nexus_hivemind_open(&hm, path) == 0);
    nexus_hivemind_read(&hm, &st);
    CHECK(st.sequence == 2);
    CHECK_NEAR(st.total_slippage, 12.5, 1e-12);
    nexus_hivemind_close(&hm);
    unlink(path);
}

static double json_value(const char *json, const char *key) {
    char pattern[64];
    snprintf(pattern, sizeof(pattern), "\"%s\"", key);
    const char *p = strstr(json, pattern);
    if (p == NULL) return NAN;
    p = strchr(p + strlen(pattern), ':');
    if (p == NULL) return NAN;
    return strtod(p + 1, NULL);
}

static void test_engine_run(void) {
    mkdir("build/engine_tmp", 0755);
    const char *telem = "build/engine_tmp/nexus_live.json";
    const char *ledger_path = "build/engine_tmp/audit_ledger.bin";
    const char *hm_path = "build/engine_tmp/hive_engine.dat";
    unlink(telem);
    unlink(ledger_path);
    unlink(hm_path);

    /* Publish target weights for the engine to consume. */
    nexus_hivemind_t hm;
    CHECK(nexus_hivemind_open(&hm, hm_path) == 0);
    const char *syms[2] = {"SPY", "QQQ"};
    const double weights[2] = {0.5, 0.2};
    CHECK(nexus_hivemind_publish_weights(&hm, 1, 2, syms, weights, 0.04) == 0);
    nexus_hivemind_close(&hm);

    nexus_engine_config_t cfg;
    nexus_engine_default_config(&cfg);
    cfg.telemetry_path = telem;
    cfg.ledger_path = ledger_path;
    cfg.hivemind_path = hm_path;
    cfg.surveillance_flag_path = "build/engine_tmp/surveillance_halt.flag";
    cfg.ghost_trigger_path = "build/engine_tmp/ghost_trigger.json";
    cfg.duration_ms = 250;
    cfg.telemetry_interval_ms = 40;
    cfg.micro_interval_ms = 5;
    cfg.initial_mid_price = 100.0;
    cfg.quiet = 1;
    CHECK(nexus_engine_run(&cfg) == 0);

    FILE *f = fopen(telem, "rb");
    CHECK(f != NULL);
    char buf[4096];
    size_t n = 0;
    if (f != NULL) {
        n = fread(buf, 1, sizeof(buf) - 1, f);
        fclose(f);
    }
    buf[n] = '\0';
    CHECK(strstr(buf, "\"status\": \"LIVE\"") != NULL);
    CHECK(strstr(buf, "\"audit_last_hash\"") != NULL);
    CHECK(json_value(buf, "events_processed") > 0.0);
    CHECK(json_value(buf, "audit_chain_len") > 0.0);
    CHECK(json_value(buf, "last_price") > 99.0 && json_value(buf, "last_price") < 101.0);
    CHECK(json_value(buf, "best_bid") > 0.0 || json_value(buf, "best_ask") > 0.0);

    nexus_ledger_report_t rep;
    nexus_ledger_verify_file(ledger_path, &rep);
    CHECK(rep.entries > 0);
    CHECK(rep.chain_breaks == 0);
    CHECK(rep.valid);

    /* Engine feedback written through the mmap bridge. */
    CHECK(nexus_hivemind_open(&hm, hm_path) == 0);
    HiveMindState st;
    nexus_hivemind_read(&hm, &st);
    CHECK(st.orders_sent >= 1);
    CHECK(st.orders_filled >= 1);
    CHECK(st.total_slippage > 0.0);
    CHECK_NEAR(st.realized_pnl, -st.total_slippage, 1e-9);
    CHECK_NEAR(st.portfolio_value, 100000.0, 1e-9);
    CHECK(st.cpp_timestamp > 0);
    nexus_hivemind_close(&hm);

    unlink(telem);
    unlink(ledger_path);
    unlink(hm_path);
}

int main(void) {
    test_queue();
    test_queue_threads();
    test_microstructure();
    test_ghost_exchange();
    test_institutional_ops();
    test_rl_policy();
    test_hivemind_bridge();
    test_engine_run();
    if (g_failures > 0) {
        fprintf(stderr, "%d of %d checks FAILED\n", g_failures, g_checks);
        return 1;
    }
    printf("[OK] all C engine tests passed (%d assertions)\n", g_checks);
    return 0;
}
