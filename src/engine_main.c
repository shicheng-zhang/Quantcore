#include "nexus/engine_main.h"

#include "nexus/audit_ledger.h"
#include "nexus/engine_sim.h"
#include "nexus/hivemind.h"
#include "nexus/limit_order_book.h"
#include "nexus/rng.h"
#include "nexus/spsc_queue.h"

#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define ENGINE_QUEUE_CAPACITY 65536u
#define ENGINE_LATENCY_RING 100000u

static atomic_bool g_running = false;

void nexus_engine_request_stop(void) { atomic_store(&g_running, false); }

static uint64_t mono_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

static uint64_t wall_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

static void sleep_ms(int ms) {
    if (ms <= 0) return;
    struct timespec ts;
    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (long)(ms % 1000) * 1000000L;
    nanosleep(&ts, NULL);
}

static void mkdir_parents(const char *path) {
    if (path == NULL) return;
    char buf[512];
    snprintf(buf, sizeof(buf), "%s", path);
    char *slash = strrchr(buf, '/');
    if (slash == NULL) return;
    *slash = '\0';
    for (char *p = buf + 1; *p; ++p) {
        if (*p == '/') {
            *p = '\0';
            mkdir(buf, 0755);
            *p = '/';
        }
    }
    mkdir(buf, 0755);
}

typedef struct {
    nexus_engine_config_t cfg;
    nexus_spsc_queue_t queue;
    nexus_lob_t lob;
    nexus_micro_sim_t micro;
    nexus_micro_sim_t fill_sim;
    nexus_ledger_t ledger;
    int ledger_ok;
    nexus_institutional_ops_t ops;
    nexus_ghost_exchange_t ghost;
    nexus_hivemind_t hivemind;
    int hivemind_ok;
    uint64_t rng_state;

    atomic_uint_fast64_t events_processed;
    atomic_uint_fast64_t sim_fills;
    _Atomic double last_price;
    _Atomic double sim_pnl;

    pthread_mutex_t latency_mutex;
    double *latency_ring;
    size_t latency_head;
    size_t latency_count;

    double current_weights[20];
    double portfolio_value;
    uint64_t last_hive_seq;
} engine_ctx_t;

static int cmp_double(const void *a, const void *b) {
    const double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}

static void write_telemetry(engine_ctx_t *c) {
    double *samples = NULL;
    size_t count = 0;
    pthread_mutex_lock(&c->latency_mutex);
    count = c->latency_count;
    if (count > 0) {
        samples = malloc(count * sizeof(double));
        if (samples != NULL) memcpy(samples, c->latency_ring, count * sizeof(double));
    }
    pthread_mutex_unlock(&c->latency_mutex);
    double mean = 0.0, p99 = 0.0, max_lat = 0.0;
    if (samples != NULL && count > 0) {
        qsort(samples, count, sizeof(double), cmp_double);
        double sum = 0.0;
        for (size_t i = 0; i < count; ++i) sum += samples[i];
        mean = sum / (double)count;
        p99 = samples[(size_t)(0.99 * (double)(count - 1))];
        max_lat = samples[count - 1];
    }
    free(samples);

    uint64_t chain_len = 0;
    char last_hash[17] = "0000000000000000";
    if (c->ledger_ok) {
        chain_len = nexus_ledger_chain_length(&c->ledger);
        nexus_ledger_last_hash_hex(&c->ledger, last_hash);
    }
    char halt_reason[64];
    nexus_ops_halt_reason(&c->ops, halt_reason, sizeof(halt_reason));

    const char *path = c->cfg.telemetry_path;
    mkdir_parents(path);
    char tmp_path[600];
    snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", path);
    FILE *f = fopen(tmp_path, "w");
    if (f == NULL) return;
    fprintf(f,
            "{\n"
            "  \"status\": \"LIVE\",\n"
            "  \"symbol\": \"BTCUSDT\",\n"
            "  \"events_processed\": %llu,\n"
            "  \"last_price\": %.6f,\n"
            "  \"latency_ns_mean\": %.3f,\n"
            "  \"latency_ns_p99\": %.3f,\n"
            "  \"latency_ns_max\": %.3f,\n"
            "  \"best_bid\": %.6f,\n"
            "  \"best_ask\": %.6f,\n"
            "  \"spread_bps\": %.6f,\n"
            "  \"ghost_active\": %s,\n"
            "  \"ghost_target\": %llu,\n"
            "  \"ghost_filled\": %llu,\n"
            "  \"ghost_theo\": %.6f,\n"
            "  \"ghost_actual\": %.6f,\n"
            "  \"ghost_slippage_usd\": %.6f,\n"
            "  \"ghost_queue\": %d,\n"
            "  \"ghost_partial_fills\": %d,\n"
            "  \"sim_fills\": %llu,\n"
            "  \"sim_pnl\": %.6f,\n"
            "  \"adverse_sel_rate\": %.6f,\n"
            "  \"avg_temp_impact\": %.6f,\n"
            "  \"avg_perm_impact\": %.6f,\n"
            "  \"latency_jitter_ns\": %.3f,\n"
            "  \"audit_chain_len\": %llu,\n"
            "  \"audit_last_hash\": \"%s\",\n"
            "  \"lit_fills\": %llu,\n"
            "  \"dark_fills\": %llu,\n"
            "  \"dark_improvement\": %.6f,\n"
            "  \"sor_dark_pct\": %.4f,\n"
            "  \"dark_improvement_max_bps\": 2.0,\n"
            "  \"kill_switch\": %s,\n"
            "  \"halt_reason\": \"%s\",\n"
            "  \"regulatory_halt\": %s\n"
            "}\n",
            (unsigned long long)atomic_load(&c->events_processed),
            atomic_load(&c->last_price), mean, p99, max_lat, nexus_lob_best_bid(&c->lob),
            nexus_lob_best_ask(&c->lob), nexus_lob_spread_bps(&c->lob),
            atomic_load(&c->ghost.reality.is_active) ? "true" : "false",
            (unsigned long long)atomic_load(&c->ghost.reality.target_shares),
            (unsigned long long)atomic_load(&c->ghost.reality.filled_shares),
            atomic_load(&c->ghost.reality.theoretical_price),
            atomic_load(&c->ghost.reality.actual_avg_price),
            atomic_load(&c->ghost.reality.total_slippage_usd),
            atomic_load(&c->ghost.reality.queue_ahead),
            atomic_load(&c->ghost.reality.partial_fills),
            (unsigned long long)atomic_load(&c->sim_fills), atomic_load(&c->sim_pnl),
            c->micro.metrics.adverse_selection_rate, c->micro.metrics.avg_temp_impact,
            c->micro.metrics.avg_perm_impact, c->micro.metrics.latency_jitter_mean,
            (unsigned long long)chain_len, last_hash,
            (unsigned long long)atomic_load(&c->ops.lit_venue_fills),
            (unsigned long long)atomic_load(&c->ops.dark_pool_fills),
            atomic_load(&c->ops.dark_pool_improvement_bps), nexus_ops_dark_pct(&c->ops),
            atomic_load(&c->ops.kill_switch) ? "true" : "false", halt_reason,
            atomic_load(&c->ops.regulatory_halt) ? "true" : "false");
    fflush(f);
    fsync(fileno(f));
    fclose(f);
    if (rename(tmp_path, path) != 0) remove(tmp_path);
}

static void *micro_thread(void *arg) {
    engine_ctx_t *c = (engine_ctx_t *)arg;
    uint64_t rng = c->rng_state ^ 0xA5A5A5A5A5A5A5A5ULL;
    while (atomic_load(&g_running)) {
        const double vol = 0.02 + (double)(nexus_rng_next(&rng) % 100) / 5000.0;
        double mid = atomic_load(&c->last_price);
        if (mid <= 0.0) mid = c->cfg.initial_mid_price;
        nexus_micro_generate_orders(&c->micro, vol, mid, &c->queue);
        (void)nexus_micro_apply_jitter(&c->micro);
        if (c->ledger_ok) nexus_ledger_append(&c->ledger, wall_ns(), "SYNTHETIC_TICK", mid, vol);
        if (nexus_rng_next(&rng) % 5 == 0) {
            nexus_ops_route_order(&c->ops, 100 + nexus_rng_next(&rng) % 900, mid);
        }
        sleep_ms(c->cfg.micro_interval_ms);
    }
    return NULL;
}

static void *consumer_thread(void *arg) {
    engine_ctx_t *c = (engine_ctx_t *)arg;
    nexus_event_t ev;
    uint64_t rng = c->rng_state ^ 0x5A5A5A5A5A5A5A5AULL;
    while (atomic_load(&g_running)) {
        if (!nexus_queue_pop(&c->queue, &ev)) {
            sleep_ms(1);
            continue;
        }
        const uint64_t t = mono_ns();
        nexus_lob_update(&c->lob, &ev);
        atomic_store(&c->last_price, ev.price);
        const uint64_t latency = t > ev.timestamp_ns ? t - ev.timestamp_ns : 0;
        pthread_mutex_lock(&c->latency_mutex);
        const size_t idx = c->latency_head % ENGINE_LATENCY_RING;
        c->latency_ring[idx] = (double)latency;
        c->latency_head++;
        if (c->latency_count < ENGINE_LATENCY_RING) c->latency_count++;
        pthread_mutex_unlock(&c->latency_mutex);

        if (c->hivemind_ok) {
            HiveMindState hs;
            nexus_hivemind_read(&c->hivemind, &hs);
            if (hs.sequence != c->last_hive_seq) {
                c->last_hive_seq = hs.sequence;
                if (!atomic_load(&c->ops.kill_switch)) {
                    double vol = hs.regime_vol > 0.0 ? hs.regime_vol : 0.05;
                    if (hs.statarb_signal != 0) {
                        double base_price = atomic_load(&c->last_price);
                        if (base_price <= 0.0) base_price = 100.0;
                        const double jitter1 = (nexus_rng_uniform(&rng) - 0.5) * 5.0;
                        const double jitter2 = (nexus_rng_uniform(&rng) - 0.5) * 5.0;
                        double price_s1 = base_price + jitter1;
                        double price_s2 = base_price / fmax(0.1, hs.statarb_hedge_ratio) + jitter2;
                        if (price_s1 < 1.0) price_s1 = 1.0;
                        if (price_s2 < 1.0) price_s2 = 1.0;
                        const uint64_t qty_s1 = 1000;
                        uint64_t qty_s2 = (uint64_t)(qty_s1 * fabs(hs.statarb_hedge_ratio));
                        if (qty_s2 == 0) qty_s2 = qty_s1;
                        const double fill1 = nexus_micro_simulate_fill(
                            &c->fill_sim, 1, price_s1, (double)qty_s1,
                            hs.statarb_signal > 0 ? NEXUS_SIDE_BUY : NEXUS_SIDE_SELL, price_s1, vol);
                        const double fill2 = nexus_micro_simulate_fill(
                            &c->fill_sim, 2, price_s2, (double)qty_s2,
                            hs.statarb_signal > 0 ? NEXUS_SIDE_SELL : NEXUS_SIDE_BUY, price_s2, vol);
                        const double notional_s1 = (double)qty_s1 * fill1;
                        const double notional_s2 = (double)qty_s2 * fill2;
                        const double entry_cost =
                            fabs(fill1 - price_s1) * (double)qty_s1 + fabs(fill2 - price_s2) * (double)qty_s2;
                        const double expected_convergence =
                            fabs(hs.statarb_spread_z) * 0.02 * fmin(notional_s1, notional_s2);
                        const double spread_pnl = expected_convergence - entry_cost;
                        nexus_hivemind_add_simulated_pnl(&c->hivemind, spread_pnl, 2);
                        atomic_store(&c->sim_pnl, atomic_load(&c->sim_pnl) + spread_pnl);
                        if (c->ledger_ok)
                            nexus_ledger_append(&c->ledger, wall_ns(), "STATARB_PAIR_EXEC",
                                                hs.statarb_spread_z, spread_pnl);
                    }
                    const uint32_t n = hs.num_assets < 20 ? hs.num_assets : 20;
                    for (uint32_t i = 0; i < n; ++i) {
                        const double target_w = hs.target_weights[i];
                        const double delta_w = target_w - c->current_weights[i];
                        if (fabs(delta_w) <= 0.001 || atomic_load(&c->ops.kill_switch)) continue;
                        const double delta_value = c->portfolio_value * delta_w;
                        const double price = atomic_load(&c->last_price);
                        if (price <= 0.0) continue;
                        const uint64_t shares = (uint64_t)(fabs(delta_value) / price);
                        if (shares <= 10) continue;
                        double avg_vol = atomic_load(&c->ghost.reality.avg_daily_volume);
                        if (avg_vol <= 0.0) avg_vol = 50000.0;
                        double slip_bps = 0.15 * vol * sqrt((double)shares / avg_vol) * 10000.0;
                        if (slip_bps < 0.5) slip_bps = 0.5;
                        if (slip_bps > 50.0) slip_bps = 50.0;
                        const double slip_price = price * (slip_bps / 10000.0);
                        const double fill_price = price + (delta_w > 0.0 ? slip_price : -slip_price);
                        const double slippage_usd = fabs(fill_price - price) * (double)shares;
                        nexus_hivemind_add_slippage(&c->hivemind, slippage_usd, 1);
                        atomic_fetch_add(&c->sim_fills, 1);
                        if (c->ledger_ok)
                            nexus_ledger_append(&c->ledger, wall_ns(), "WEIGHT_REBALANCE", slip_bps,
                                                slippage_usd);
                        c->current_weights[i] = target_w;
                    }
                    nexus_hivemind_set_portfolio_value(&c->hivemind, c->portfolio_value);
                }
            }
        }
        atomic_fetch_add(&c->events_processed, 1);
    }
    return NULL;
}

static void *telemetry_thread(void *arg) {
    engine_ctx_t *c = (engine_ctx_t *)arg;
    const int interval = c->cfg.telemetry_interval_ms > 0 ? c->cfg.telemetry_interval_ms : 500;
    while (atomic_load(&g_running)) {
        sleep_ms(interval);
        if (!atomic_load(&g_running)) break;
        nexus_ops_check_surveillance(&c->ops, c->cfg.surveillance_flag_path);
        write_telemetry(c);
    }
    return NULL;
}

static int json_number(const char *json, const char *key, double *out) {
    char pattern[64];
    snprintf(pattern, sizeof(pattern), "\"%s\"", key);
    const char *p = strstr(json, pattern);
    if (p == NULL) return 0;
    p = strchr(p + strlen(pattern), ':');
    if (p == NULL) return 0;
    ++p;
    char *end = NULL;
    const double v = strtod(p, &end);
    if (end == p) return 0;
    *out = v;
    return 1;
}

static void *ghost_thread(void *arg) {
    engine_ctx_t *c = (engine_ctx_t *)arg;
    while (atomic_load(&g_running)) {
        if (!atomic_load(&c->ghost.reality.is_active)) {
            FILE *f = fopen(c->cfg.ghost_trigger_path, "r");
            if (f != NULL) {
                char buf[512];
                const size_t n = fread(buf, 1, sizeof(buf) - 1, f);
                fclose(f);
                buf[n] = '\0';
                double shares = 0.0, vol = 0.0;
                if (json_number(buf, "shares", &shares) && json_number(buf, "vol", &vol) &&
                    shares > 0.0 && vol > 0.0) {
                    double price = atomic_load(&c->ghost.reality.current_market_price);
                    if (price <= 0.0) price = atomic_load(&c->last_price);
                    if (price <= 0.0) price = c->cfg.initial_mid_price;
                    remove(c->cfg.ghost_trigger_path);
                    nexus_ghost_simulate_execution(&c->ghost, (uint64_t)shares, price, vol,
                                                   NEXUS_SIDE_BUY);
                }
            }
        }
        sleep_ms(25);
    }
    return NULL;
}

void nexus_engine_default_config(nexus_engine_config_t *cfg) {
    if (cfg == NULL) return;
    memset(cfg, 0, sizeof(*cfg));
    cfg->telemetry_path = "data/nexus_live.json";
    cfg->ledger_path = "data/audit_ledger.bin";
    cfg->hivemind_path = "data/hivemind.dat";
    cfg->surveillance_flag_path = "data/surveillance_halt.flag";
    cfg->ghost_trigger_path = "data/ghost_trigger.json";
    cfg->dark_pool_pct = 0.30;
    cfg->duration_ms = 0;
    cfg->telemetry_interval_ms = 500;
    cfg->micro_interval_ms = 10;
    cfg->initial_mid_price = 40000.0;
}

int nexus_engine_run(const nexus_engine_config_t *cfg) {
    if (cfg == NULL) return -1;
    engine_ctx_t *c = calloc(1, sizeof(*c));
    if (c == NULL) return -1;
    c->cfg = *cfg;
    if (c->cfg.telemetry_path == NULL) c->cfg.telemetry_path = "data/nexus_live.json";
    if (c->cfg.ledger_path == NULL) c->cfg.ledger_path = "data/audit_ledger.bin";
    if (c->cfg.hivemind_path == NULL) c->cfg.hivemind_path = "data/hivemind.dat";
    if (c->cfg.surveillance_flag_path == NULL) c->cfg.surveillance_flag_path = "data/surveillance_halt.flag";
    if (c->cfg.ghost_trigger_path == NULL) c->cfg.ghost_trigger_path = "data/ghost_trigger.json";
    if (c->cfg.telemetry_interval_ms <= 0) c->cfg.telemetry_interval_ms = 500;
    if (c->cfg.micro_interval_ms <= 0) c->cfg.micro_interval_ms = 10;
    if (c->cfg.initial_mid_price <= 0.0) c->cfg.initial_mid_price = 40000.0;
    c->rng_state = 0x1234ABCD5678EF90ULL;
    atomic_init(&c->events_processed, 0);
    atomic_init(&c->sim_fills, 0);
    atomic_init(&c->last_price, 0.0);
    atomic_init(&c->sim_pnl, 0.0);
    c->portfolio_value = 100000.0;
    pthread_mutex_init(&c->latency_mutex, NULL);
    c->latency_ring = calloc(ENGINE_LATENCY_RING, sizeof(double));
    if (c->latency_ring == NULL) {
        free(c);
        return -1;
    }
    if (nexus_queue_init(&c->queue, ENGINE_QUEUE_CAPACITY) != 0) {
        free(c->latency_ring);
        pthread_mutex_destroy(&c->latency_mutex);
        free(c);
        return -1;
    }
    nexus_lob_reset(&c->lob);
    nexus_micro_init(&c->micro, 42);
    nexus_micro_init(&c->fill_sim, 43);
    nexus_ops_init(&c->ops, c->cfg.dark_pool_pct);
    nexus_ghost_init(&c->ghost, 44);
    mkdir_parents(c->cfg.ledger_path);
    c->ledger_ok = nexus_ledger_init(&c->ledger, c->cfg.ledger_path) == 0;
    mkdir_parents(c->cfg.hivemind_path);
    c->hivemind_ok = nexus_hivemind_open(&c->hivemind, c->cfg.hivemind_path) == 0;
    if (!c->cfg.quiet) {
        printf("=== NEXUS SMALL-C ENGINE ===\n");
        printf("[NEXUS] queue=%u events, ledger=%s, hivemind=%s\n", ENGINE_QUEUE_CAPACITY,
               c->ledger_ok ? "on" : "off", c->hivemind_ok ? "on" : "off");
    }

    atomic_store(&g_running, true);
    pthread_t th_micro, th_consumer, th_telemetry, th_ghost;
    const int ok_micro = pthread_create(&th_micro, NULL, micro_thread, c) == 0;
    const int ok_consumer = pthread_create(&th_consumer, NULL, consumer_thread, c) == 0;
    const int ok_telemetry = pthread_create(&th_telemetry, NULL, telemetry_thread, c) == 0;
    const int ok_ghost = pthread_create(&th_ghost, NULL, ghost_thread, c) == 0;

    if (ok_micro && ok_consumer && ok_telemetry && ok_ghost) {
        if (c->cfg.duration_ms > 0) {
            const uint64_t start = mono_ns();
            while (atomic_load(&g_running) &&
                   mono_ns() - start < (uint64_t)c->cfg.duration_ms * 1000000ULL) {
                sleep_ms(10);
            }
            nexus_engine_request_stop();
        } else {
            while (atomic_load(&g_running)) sleep_ms(50);
        }
    }
    nexus_engine_request_stop();
    if (ok_micro) pthread_join(th_micro, NULL);
    if (ok_consumer) pthread_join(th_consumer, NULL);
    if (ok_telemetry) pthread_join(th_telemetry, NULL);
    if (ok_ghost) pthread_join(th_ghost, NULL);

    write_telemetry(c);
    if (!c->cfg.quiet) printf("[NEXUS] Engine stopped after %llu events\n",
                              (unsigned long long)atomic_load(&c->events_processed));

    if (c->hivemind_ok) nexus_hivemind_close(&c->hivemind);
    if (c->ledger_ok) nexus_ledger_destroy(&c->ledger);
    nexus_ops_destroy(&c->ops);
    nexus_queue_destroy(&c->queue);
    pthread_mutex_destroy(&c->latency_mutex);
    free(c->latency_ring);
    const int rc = (ok_micro && ok_consumer && ok_telemetry && ok_ghost) ? 0 : -1;
    free(c);
    return rc;
}
