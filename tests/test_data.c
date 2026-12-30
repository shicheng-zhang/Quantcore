/* Tests for Phase 3 data modules: SQLite paper ledger, tick store, provider
 * CSV parsing, and seed guard. */
#include "quantcore/paper_ledger.h"
#include "quantcore/provider.h"
#include "quantcore/seed_guard.h"
#include "quantcore/tick_store.h"

#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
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

static void test_paper_ledger(void) {
    qc_paper_ledger_t ledger;
    CHECK(qc_ledger_open(&ledger, ":memory:") == 0);
    qc_ledger_state_t state;
    CHECK(qc_ledger_get_state(&ledger, &state) == 0);
    CHECK_NEAR(state.cash, 1000000.0, 1e-9);
    CHECK_NEAR(state.initial_cash, 1000000.0, 1e-9);
    CHECK(state.n_positions == 0);

    double realized = -1.0;
    CHECK(qc_ledger_execute_fill(&ledger, "AAPL", "BUY", 10, 100.0, 2.0, 1.0, &realized) == 0);
    CHECK_NEAR(realized, 0.0, 1e-12);
    CHECK(qc_ledger_get_state(&ledger, &state) == 0);
    CHECK_NEAR(state.cash, 998999.0, 1e-6);
    CHECK(state.n_positions == 1);
    CHECK(strcmp(state.positions[0].symbol, "AAPL") == 0);
    CHECK_NEAR(state.positions[0].qty, 10.0, 1e-12);
    CHECK_NEAR(state.positions[0].avg_cost, 100.0, 1e-12);

    qc_ledger_position_t open_pos[4];
    size_t n_open = 0;
    CHECK(qc_ledger_get_open_positions(&ledger, open_pos, 4, &n_open) == 0);
    CHECK(n_open == 1);
    CHECK(open_pos[0].opened_ts > 0);
    const int64_t first_opened = open_pos[0].opened_ts;

    /* Add to the long: weighted average cost. */
    CHECK(qc_ledger_execute_fill(&ledger, "AAPL", "BUY", 10, 110.0, 0.0, 0.0, &realized) == 0);
    CHECK_NEAR(realized, 0.0, 1e-12);
    CHECK(qc_ledger_get_state(&ledger, &state) == 0);
    CHECK_NEAR(state.cash, 997899.0, 1e-6);
    CHECK_NEAR(state.positions[0].qty, 20.0, 1e-12);
    CHECK_NEAR(state.positions[0].avg_cost, 105.0, 1e-12);

    /* Partial close: realized P&L is measured against the average cost. */
    CHECK(qc_ledger_execute_fill(&ledger, "AAPL", "SELL", 5, 120.0, 0.0, 0.0, &realized) == 0);
    CHECK_NEAR(realized, 75.0, 1e-9);
    CHECK(qc_ledger_get_state(&ledger, &state) == 0);
    CHECK_NEAR(state.cash, 998499.0, 1e-6);
    CHECK_NEAR(state.positions[0].qty, 15.0, 1e-12);
    CHECK_NEAR(state.positions[0].avg_cost, 105.0, 1e-12);
    CHECK(qc_ledger_get_open_positions(&ledger, open_pos, 4, &n_open) == 0);
    CHECK(open_pos[0].opened_ts == first_opened);

    /* Full close. */
    CHECK(qc_ledger_execute_fill(&ledger, "AAPL", "SELL", 15, 100.0, 0.0, 0.0, &realized) == 0);
    CHECK_NEAR(realized, -75.0, 1e-9);
    CHECK(qc_ledger_get_state(&ledger, &state) == 0);
    CHECK(state.n_positions == 0);
    CHECK_NEAR(state.cash, 999999.0, 1e-6);

    CHECK(qc_ledger_trade_count(&ledger) == 4);
    qc_trade_row_t trades[8];
    size_t n_trades = 0;
    CHECK(qc_ledger_recent_trades(&ledger, 20, trades, 8, &n_trades) == 0);
    CHECK(n_trades == 4);
    CHECK(strcmp(trades[0].side, "SELL") == 0);
    CHECK_NEAR(trades[0].qty, 15.0, 1e-12);
    CHECK_NEAR(trades[0].price, 100.0, 1e-12);
    CHECK(strcmp(trades[3].side, "BUY") == 0);
    CHECK_NEAR(trades[3].slippage_bps, 2.0, 1e-12);
    double avg_slip = 0.0;
    int slip_count = 0;
    CHECK(qc_ledger_avg_slippage(&ledger, &avg_slip, &slip_count) == 0);
    CHECK(slip_count == 4);
    CHECK_NEAR(avg_slip, 0.5, 1e-12);
    n_trades = 0;
    CHECK(qc_ledger_recent_trades(&ledger, 2, trades, 8, &n_trades) == 0);
    CHECK(n_trades == 2);

    /* Reset returns cash and clears positions and trades. */
    qc_ledger_reset(&ledger);
    CHECK(qc_ledger_get_state(&ledger, &state) == 0);
    CHECK_NEAR(state.cash, 1000000.0, 1e-9);
    CHECK(state.n_positions == 0);
    CHECK(qc_ledger_trade_count(&ledger) == 0);
    CHECK(qc_ledger_avg_slippage(&ledger, &avg_slip, &slip_count) == -1);

    /* Short position: average cost and realized P&L on the short side. */
    CHECK(qc_ledger_execute_fill(&ledger, "MSFT", "SELL", 5, 50.0, 0.0, 0.0, &realized) == 0);
    CHECK_NEAR(realized, 0.0, 1e-12);
    CHECK(qc_ledger_get_state(&ledger, &state) == 0);
    CHECK(state.n_positions == 1);
    CHECK_NEAR(state.positions[0].qty, -5.0, 1e-12);
    CHECK_NEAR(state.positions[0].avg_cost, 50.0, 1e-12);
    CHECK_NEAR(state.cash, 1000250.0, 1e-6);
    CHECK(qc_ledger_execute_fill(&ledger, "MSFT", "BUY", 2, 40.0, 0.0, 0.0, &realized) == 0);
    CHECK_NEAR(realized, 20.0, 1e-9);
    CHECK(qc_ledger_get_state(&ledger, &state) == 0);
    CHECK_NEAR(state.positions[0].qty, -3.0, 1e-12);
    CHECK_NEAR(state.positions[0].avg_cost, 50.0, 1e-12);
    /* Flip short -> long at 60: realize the remaining short, long basis = 60. */
    CHECK(qc_ledger_execute_fill(&ledger, "MSFT", "BUY", 10, 60.0, 0.0, 0.0, &realized) == 0);
    CHECK_NEAR(realized, -30.0, 1e-9);
    CHECK(qc_ledger_get_state(&ledger, &state) == 0);
    CHECK_NEAR(state.positions[0].qty, 7.0, 1e-12);
    CHECK_NEAR(state.positions[0].avg_cost, 60.0, 1e-12);
    CHECK(qc_ledger_execute_fill(&ledger, "MSFT", "SELL", 7, 70.0, 0.0, 0.0, &realized) == 0);
    CHECK_NEAR(realized, 70.0, 1e-9);
    CHECK(qc_ledger_get_state(&ledger, &state) == 0);
    CHECK(state.n_positions == 0);

    /* Invalid arguments do not mutate the ledger. */
    CHECK(qc_ledger_execute_fill(&ledger, "MSFT", "HOLD", 1, 10.0, 0.0, 0.0, &realized) == -1);
    CHECK(qc_ledger_execute_fill(&ledger, "MSFT", "BUY", 0, 10.0, 0.0, 0.0, &realized) == -1);
    CHECK(qc_ledger_execute_fill(&ledger, "MSFT", "BUY", -5, 10.0, 0.0, 0.0, &realized) == -1);
    CHECK(qc_ledger_trade_count(&ledger) == 4);

    qc_ledger_close(&ledger);

    /* File-backed round trip: data persists across close/open. */
    const char *path = "build/test_data_ledger.db";
    unlink(path);
    CHECK(qc_ledger_open(&ledger, path) == 0);
    CHECK(qc_ledger_execute_fill(&ledger, "SPY", "BUY", 3, 400.0, 1.0, 0.5, NULL) == 0);
    qc_ledger_close(&ledger);
    CHECK(qc_ledger_open(&ledger, path) == 0);
    CHECK(qc_ledger_get_state(&ledger, &state) == 0);
    CHECK(state.n_positions == 1);
    CHECK(strcmp(state.positions[0].symbol, "SPY") == 0);
    CHECK_NEAR(state.positions[0].qty, 3.0, 1e-12);
    CHECK_NEAR(state.cash, 1000000.0 - 1200.5, 1e-6);
    qc_ledger_close(&ledger);
    unlink(path);
}

static void test_tick_store(void) {
    qc_tick_store_t store;
    CHECK(qc_tick_store_open(&store, ":memory:") == 0);
    const int64_t sec = 1000000000LL;
    const int64_t base = 1500LL * sec; /* 00:25 UTC, aligned to 5-minute buckets */

    qc_tick_t ticks[5];
    const int64_t offs[5] = {0, 30, 50, 60, 90};
    const double prices[5] = {100, 101, 99, 102, 103};
    const double vols[5] = {10, 20, 5, 30, 10};
    for (int i = 0; i < 5; ++i) {
        memset(&ticks[i], 0, sizeof(ticks[i]));
        snprintf(ticks[i].symbol, sizeof(ticks[i].symbol), "aapl");
        ticks[i].timestamp_ns = base + offs[i] * sec;
        ticks[i].price = prices[i];
        ticks[i].volume = vols[i];
    }
    CHECK(qc_tick_store_insert_ticks(&store, "aapl", ticks, 5) == 0);

    qc_tick_t got[8];
    size_t n = 0;
    CHECK(qc_tick_store_get_ticks(&store, "AAPL", 0, 0, 0, got, 8, &n) == 0);
    CHECK(n == 5);
    CHECK(got[0].timestamp_ns == base);
    CHECK_NEAR(got[4].price, 103.0, 1e-12);
    n = 0;
    CHECK(qc_tick_store_get_ticks(&store, "AAPL", base + 30 * sec, base + 60 * sec, 1, got, 8, &n) == 0);
    CHECK(n == 3);
    CHECK(got[0].timestamp_ns == base + 30 * sec);
    CHECK(got[2].timestamp_ns == base + 60 * sec);
    n = 0;
    CHECK(qc_tick_store_get_ticks(&store, "MSFT", 0, 0, 0, got, 8, &n) == 0);
    CHECK(n == 0);

    /* 1-minute bars built from ticks. */
    qc_bar_t bars[8];
    n = 0;
    CHECK(qc_tick_store_get_bars(&store, "AAPL", 60 * sec, 0, 0, 0, bars, 8, &n) == 0);
    CHECK(n == 2);
    CHECK(bars[0].timestamp_ns == base);
    CHECK_NEAR(bars[0].open, 100.0, 1e-12);
    CHECK_NEAR(bars[0].high, 101.0, 1e-12);
    CHECK_NEAR(bars[0].low, 99.0, 1e-12);
    CHECK_NEAR(bars[0].close, 99.0, 1e-12);
    CHECK_NEAR(bars[0].volume, 35.0, 1e-12);
    CHECK(bars[1].timestamp_ns == base + 60 * sec);
    CHECK_NEAR(bars[1].open, 102.0, 1e-12);
    CHECK_NEAR(bars[1].high, 103.0, 1e-12);
    CHECK_NEAR(bars[1].low, 102.0, 1e-12);
    CHECK_NEAR(bars[1].close, 103.0, 1e-12);
    CHECK_NEAR(bars[1].volume, 40.0, 1e-12);

    /* 5-minute aggregation. */
    n = 0;
    CHECK(qc_tick_store_get_bars(&store, "AAPL", 300LL * sec, 0, 0, 0, bars, 8, &n) == 0);
    CHECK(n == 1);
    CHECK(bars[0].timestamp_ns == base);
    CHECK_NEAR(bars[0].open, 100.0, 1e-12);
    CHECK_NEAR(bars[0].high, 103.0, 1e-12);
    CHECK_NEAR(bars[0].low, 99.0, 1e-12);
    CHECK_NEAR(bars[0].close, 103.0, 1e-12);
    CHECK_NEAR(bars[0].volume, 75.0, 1e-12);

    /* Session filter: only the first minute bar is inside [base, base+30s]. */
    n = 0;
    CHECK(qc_tick_store_get_bars(&store, "AAPL", 60 * sec, base, base + 30 * sec, 1, bars, 8, &n) == 0);
    CHECK(n == 1);
    CHECK(bars[0].timestamp_ns == base);

    /* Volume profile from 1-minute bars. */
    qc_volume_profile_t vp;
    CHECK(qc_tick_store_volume_profile(&store, "AAPL", 0, 0, 0, 8, &vp) == 0);
    CHECK(vp.n_levels == 8);
    CHECK(vp.poc >= 99.0 && vp.poc <= 103.0);

    /* Rebuilding the 1-minute bars is idempotent (no duplicate bar rows). */
    CHECK(qc_tick_store_insert_ticks(&store, "AAPL", ticks, 0) == 0);
    n = 0;
    CHECK(qc_tick_store_get_bars(&store, "AAPL", 60 * sec, 0, 0, 0, bars, 8, &n) == 0);
    CHECK(n == 2);
    CHECK_NEAR(bars[0].volume, 35.0, 1e-12);

    /* Time-of-day curve and RVOL (slot 5 = 00:25..00:29 UTC). */
    CHECK(qc_tick_store_update_tod(&store, "AAPL") == 0);
    CHECK_NEAR(qc_tick_store_get_rvol(&store, "AAPL", 75.0, 5), 2.0, 1e-9);
    CHECK_NEAR(qc_tick_store_get_rvol(&store, "AAPL", 75.0, 999), 1.0, 1e-12);
    CHECK_NEAR(qc_tick_store_get_rvol(&store, "MSFT", 10.0, 5), 1.0, 1e-12);

    qc_tick_store_close(&store);

    /* File-backed persistence. */
    const char *path = "build/test_data_ticks.db";
    unlink(path);
    CHECK(qc_tick_store_open(&store, path) == 0);
    CHECK(qc_tick_store_insert_ticks(&store, "SPY", ticks, 2) == 0);
    qc_tick_store_close(&store);
    CHECK(qc_tick_store_open(&store, path) == 0);
    n = 0;
    CHECK(qc_tick_store_get_bars(&store, "SPY", 60 * sec, 0, 0, 0, bars, 8, &n) == 0);
    CHECK(n == 1);
    CHECK_NEAR(bars[0].volume, 30.0, 1e-12);
    qc_tick_store_close(&store);
    unlink(path);
}

static void test_provider(void) {
    const char *csv =
        "Date,Open,High,Low,Close,Volume\r\n"
        "2024-01-02,10,11,9,10.5,1000\r\n"
        "2024-01-03,10.5,12,10,11.5,2000\r\n"
        "2024-01-04,10,11,9,NA,0\r\n"
        "bad line\r\n"
        "2024-01-05 09:30:00,11,12,10,11.75,500\r\n";
    qc_bar_t bars[8];
    size_t n = 0;
    CHECK(qc_provider_parse_csv_string(csv, bars, 8, &n) == 0);
    CHECK(n == 3);
    CHECK(bars[0].timestamp_ns == (int64_t)timegm(&(struct tm){.tm_year = 124, .tm_mon = 0, .tm_mday = 2}) * 1000000000LL);
    CHECK_NEAR(bars[0].open, 10.0, 1e-12);
    CHECK_NEAR(bars[0].close, 10.5, 1e-12);
    CHECK_NEAR(bars[0].volume, 1000.0, 1e-12);
    CHECK_NEAR(bars[1].close, 11.5, 1e-12);
    CHECK_NEAR(bars[2].close, 11.75, 1e-12);
    /* 09:30 on 2024-01-05 UTC = midnight + 9.5 hours */
    const int64_t day_ns = bars[2].timestamp_ns - (int64_t)timegm(&(struct tm){.tm_year = 124, .tm_mon = 0, .tm_mday = 5}) * 1000000000LL;
    CHECK(day_ns == (int64_t)(9 * 3600 + 30 * 60) * 1000000000LL);
    /* Capacity is respected. */
    n = 0;
    CHECK(qc_provider_parse_csv_string(csv, bars, 2, &n) == 0);
    CHECK(n == 2);
    CHECK(qc_provider_parse_csv_string(NULL, bars, 2, &n) == -1);

    char stooq[32];
    CHECK(strcmp(qc_provider_stooq_symbol("BTC-USD", stooq, sizeof(stooq)), "btcusd") == 0);
    CHECK(strcmp(qc_provider_stooq_symbol(" aapl ", stooq, sizeof(stooq)), "aapl.us") == 0);
    CHECK(qc_provider_stooq_symbol("ABCDEF", stooq, sizeof(stooq)) == NULL);
    CHECK(qc_provider_stooq_symbol("ABC-DEF", stooq, sizeof(stooq)) == NULL);

    /* Load the converted SPY history. */
    static qc_bar_t spy[9000];
    n = 0;
    CHECK(qc_provider_load_symbol("data", "spy", spy, 9000, &n) == 0);
    CHECK(n > 8000);
    CHECK(spy[0].close > 0);
    CHECK_NEAR(spy[n - 1].close, 735.53998, 1e-4);
    for (size_t i = 1; i < n; ++i) CHECK(spy[i].timestamp_ns > spy[i - 1].timestamp_ns);
    n = 0;
    CHECK(qc_provider_load_symbol("data", "NOPE", spy, 9000, &n) == -1);
    CHECK(qc_provider_load_csv("build/no_such_file.csv", spy, 9000, &n) == -1);

#ifndef QC_HAVE_CURL
    n = 0;
    CHECK(qc_provider_fetch_ohlcv("SPY", "1mo", "1d", spy, 100, &n) == -1);
    CHECK(n == 0);
    CHECK(strlen(qc_provider_last_error()) > 0);
#endif
}

static void write_meta(const char *path, const char *text) {
    FILE *f = fopen(path, "w");
    if (f != NULL) {
        fputs(text, f);
        fclose(f);
    }
}

static void test_seed_guard(void) {
    const char *dir = "build/test_seed";
    const char *data_dir = "build/test_seed/data";
    const char *meta = "build/test_seed/meta.json";
    mkdir(dir, 0755);
    mkdir(data_dir, 0755);
    const char *csv_path = "build/test_seed/data/SPY.csv";
    write_meta(csv_path, "Date,Open,High,Low,Close,Volume\n");
    unlink(meta);

    qc_seed_status_t st;
    CHECK(qc_seed_check(meta, data_dir, 0, &st) == 0);
    CHECK(st.boot_count == 1);
    CHECK(st.needs_reseed == 0);
    CHECK(st.data_age_days < 0.01);
    CHECK(strlen(st.reasons) == 0);
    int boot = -1, reseed = -1;
    CHECK(qc_seed_read_meta(meta, &boot, &reseed) == 0);
    CHECK(boot == 1);
    CHECK(reseed == 0);

    /* Boot limit: pre-load 50 boots, the next one triggers a reseed. */
    write_meta(meta, "{\"boot_count\": 50, \"reseed_count\": 3}\n");
    CHECK(qc_seed_check(meta, data_dir, 0, &st) == 0);
    CHECK(st.boot_count == 51);
    CHECK(st.needs_reseed == 1);
    CHECK(strstr(st.reasons, "BOOT_LIMIT") != NULL);
    CHECK(qc_seed_read_meta(meta, &boot, &reseed) == 0);
    CHECK(boot == 0);
    CHECK(reseed == 4);

    /* Forced reseed. */
    CHECK(qc_seed_check(meta, data_dir, 1, &st) == 0);
    CHECK(st.needs_reseed == 1);
    CHECK(strstr(st.reasons, "FORCED") != NULL);
    CHECK(st.boot_count == 1);
    CHECK(qc_seed_read_meta(meta, &boot, &reseed) == 0);
    CHECK(boot == 0);
    CHECK(reseed == 5);

    /* Stale data: set the CSV mtime 10 days in the past. */
    const time_t now = time(NULL);
    struct timespec ts_old[2] = {{now - 10 * 86400, 0}, {now - 10 * 86400, 0}};
    CHECK(utimensat(AT_FDCWD, csv_path, ts_old, 0) == 0);
    CHECK(qc_seed_check(meta, data_dir, 0, &st) == 0);
    CHECK(st.data_age_days > 9.9 && st.data_age_days < 10.1);
    CHECK(st.needs_reseed == 1);
    CHECK(strstr(st.reasons, "DATA_STALE") != NULL);
    CHECK(qc_seed_read_meta(meta, &boot, &reseed) == 0);
    CHECK(boot == 0);
    CHECK(reseed == 6);

    struct timespec ts_now[2] = {{now, 0}, {now, 0}};
    CHECK(utimensat(AT_FDCWD, csv_path, ts_now, 0) == 0);
    CHECK(qc_seed_check(meta, data_dir, 0, &st) == 0);
    CHECK(st.needs_reseed == 0);
    CHECK(st.boot_count == 1);

    /* Missing data directory counts as stale. */
    CHECK(qc_seed_check(meta, "build/test_seed/missing_dir", 0, &st) == 0);
    CHECK_NEAR(st.data_age_days, 999.0, 1e-9);
    CHECK(st.needs_reseed == 1);
    CHECK(strstr(st.reasons, "DATA_STALE") != NULL);

    unlink(meta);
    unlink(csv_path);
}

int main(void) {
    test_paper_ledger();
    test_tick_store();
    test_provider();
    test_seed_guard();
    if (g_failures > 0) {
        fprintf(stderr, "%d of %d checks FAILED\n", g_failures, g_checks);
        return 1;
    }
    printf("[OK] all C data tests passed (%d assertions)\n", g_checks);
    return 0;
}
