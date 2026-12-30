/* Tests for Phase 7 C ports: macro desk, alt-data sentiment + feed, time
 * machine, risk gauntlet, day-trading indicators/intraday JSON, statarb daemon,
 * seed guard and security policy.
 *
 * Golden RSI values were recorded from the Python
 * IntradaySignalEngine.calculate_rsi on the same 16 closes.
 */
#include "quantcore/alt_data.h"
#include "quantcore/day_trading.h"
#include "quantcore/json.h"
#include "quantcore/macro.h"
#include "quantcore/security.h"
#include "quantcore/seed_guard.h"
#include "quantcore/time_machine.h"
#include "nexus/hivemind_daemon.h"

#include <limits.h>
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

static void make_tmp(char *out, size_t cap) {
    snprintf(out, cap, "/tmp/qc_p7_XXXXXX");
    if (mkdtemp(out) == NULL) {
        perror("mkdtemp");
        exit(2);
    }
}

static void cleanup_tmp(const char *dir) {
    char cmd[512];
    snprintf(cmd, sizeof(cmd), "rm -rf '%s'", dir);
    if (system(cmd) != 0) { /* best effort */ }
}

static int link_csv(const char *tmp) {
    char src[PATH_MAX], dst[512];
    if (realpath("data/csv", src) == NULL) return -1;
    snprintf(dst, sizeof(dst), "%s/csv", tmp);
    return symlink(src, dst);
}

static void test_macro(void) {
    const char *regime = NULL, *color = NULL, *rotation = NULL;
    qc_macro_classify(30.0, 4.0, 100.0, &regime, &color, &rotation);
    CHECK(strcmp(regime, "RISK-OFF") == 0);
    CHECK(strcmp(color, "red") == 0);
    CHECK(strstr(rotation, "cash and gold") != NULL);

    qc_macro_classify(18.0, 3.0, 95.0, &regime, &color, &rotation);
    CHECK(strcmp(regime, "STAGFLATION") == 0);
    CHECK(strcmp(color, "yellow") == 0);

    qc_macro_classify(18.0, 4.0, 100.0, &regime, &color, &rotation);
    CHECK(strcmp(regime, "RISK-ON") == 0);
    CHECK(strcmp(color, "green") == 0);

    /* Boundaries: VIX > 25, US10Y > 5, and strict < 3.5/< 102. */
    qc_macro_classify(25.0, 4.0, 100.0, &regime, &color, &rotation);
    CHECK(strcmp(regime, "RISK-ON") == 0);
    qc_macro_classify(20.0, 5.0, 100.0, &regime, &color, &rotation);
    CHECK(strcmp(regime, "RISK-ON") == 0);
    qc_macro_classify(20.0, 3.4, 102.0, &regime, &color, &rotation);
    CHECK(strcmp(regime, "RISK-ON") == 0);

    double value = 0.0;
    char date[32] = "";
    const char *csv =
        "observation_date,VIXCLS\r\n"
        "2026-01-01,20.5\r\n"
        "2026-01-02,\r\n"
        "2026-01-03,.\r\n"
        "2026-01-04,NA\r\n";
    CHECK(qc_macro_parse_fred_csv(csv, &value, date, sizeof(date)) == 0);
    CHECK_NEAR(value, 20.5, 1e-12);
    CHECK(strcmp(date, "2026-01-01") == 0);
    CHECK(qc_macro_parse_fred_csv("observation_date,VIXCLS\n", &value, date, sizeof(date)) == -1);

    char tmp[256];
    make_tmp(tmp, sizeof(tmp));
    qc_sb_t sb;
    qc_sb_init(&sb);
    CHECK(qc_macro_get_regime_json(tmp, &sb) == 0);
    CHECK(strstr(qc_sb_cstr(&sb), "\"status\":\"NOT_CONNECTED\"") != NULL);
    CHECK(strstr(qc_sb_cstr(&sb), "\"regime\":\"UNKNOWN\"") != NULL);
    qc_sb_free(&sb);

    qc_macro_series_t s;
    memset(&s, 0, sizeof(s));
    s.has_vix = s.has_us10y = s.has_dxy = 1;
    s.vix = 18.0;
    s.us10y = 4.0;
    s.dxy = 100.0;
    snprintf(s.vix_date, sizeof(s.vix_date), "2026-01-02");
    snprintf(s.us10y_date, sizeof(s.us10y_date), "2026-01-02");
    snprintf(s.dxy_date, sizeof(s.dxy_date), "2026-01-02");
    CHECK(qc_macro_save_cache(tmp, (int64_t)time(NULL), &s) == 0);

    int64_t fetched = 0;
    qc_macro_series_t loaded;
    CHECK(qc_macro_load_cache(tmp, &fetched, &loaded) == 1);
    CHECK(loaded.has_vix && loaded.has_us10y && loaded.has_dxy);
    CHECK_NEAR(loaded.vix, 18.0, 1e-9);
    CHECK_NEAR(loaded.us10y, 4.0, 1e-9);
    CHECK_NEAR(loaded.dxy, 100.0, 1e-9);
    CHECK(strcmp(loaded.vix_date, "2026-01-02") == 0);

    qc_sb_init(&sb);
    CHECK(qc_macro_get_regime_json(tmp, &sb) == 0);
    CHECK(strstr(qc_sb_cstr(&sb), "\"status\":\"OK\"") != NULL);
    CHECK(strstr(qc_sb_cstr(&sb), "\"regime\":\"RISK-ON\"") != NULL);
    CHECK(strstr(qc_sb_cstr(&sb), "\"color\":\"green\"") != NULL);
    qc_sb_free(&sb);

    CHECK(qc_macro_save_cache(tmp, (int64_t)time(NULL) - 7200, &s) == 0);
    qc_sb_init(&sb);
    CHECK(qc_macro_get_regime_json(tmp, &sb) == 0);
    CHECK(strstr(qc_sb_cstr(&sb), "\"status\":\"CACHED\"") != NULL);
    CHECK(strstr(qc_sb_cstr(&sb), "Showing cached FRED data") != NULL);
    qc_sb_free(&sb);
    cleanup_tmp(tmp);
}

static int count_substr(const char *hay, const char *needle) {
    int count = 0;
    const size_t nlen = strlen(needle);
    for (const char *p = hay; (p = strstr(p, needle)) != NULL; p += nlen) ++count;
    return count;
}

static void test_alt_data(void) {
    const double good = qc_sentiment_score("Strong earnings beat lifts stock to record high");
    const double bad = qc_sentiment_score("Fraud investigation and massive losses crash shares");
    CHECK(good > 0.1);
    CHECK(bad < -0.1);
    CHECK(qc_sentiment_score("good") > 0.0);
    CHECK(qc_sentiment_score("not good") < qc_sentiment_score("good"));
    const double conf = qc_sentiment_confidence("Strong earnings beat lifts stock", good);
    CHECK(conf >= 0.50 && conf <= 0.99);
    CHECK(qc_sentiment_confidence("", 0.0) >= 0.50);

    char tmp[256];
    make_tmp(tmp, sizeof(tmp));
    qc_sb_t item;
    qc_sb_init(&item);
    CHECK(qc_satellite_ingest(tmp, "Company raises guidance on strong demand", "wire", &item) == 0);
    CHECK(strstr(qc_sb_cstr(&item), "\"headline\":\"Company raises guidance on strong demand\"") != NULL);
    CHECK(strstr(qc_sb_cstr(&item), "\"sentiment_score\":") != NULL);
    qc_sb_free(&item);

    CHECK(qc_satellite_ingest(tmp, "Regulator opens probe into accounting", "wire", NULL) == 0);
    qc_sb_t feed;
    qc_sb_init(&feed);
    CHECK(qc_satellite_feed_json(tmp, &feed) == 0);
    const char *json = qc_sb_cstr(&feed);
    const char *a = strstr(json, "Company raises guidance");
    const char *b = strstr(json, "Regulator opens probe");
    CHECK(a != NULL && b != NULL);
    CHECK(b < a); /* newest first */

    /* Duplicate headline leaves the stored feed unchanged. */
    CHECK(qc_satellite_ingest(tmp, "Regulator opens probe into accounting", "wire", NULL) == 0);
    qc_sb_t feed2;
    qc_sb_init(&feed2);
    CHECK(qc_satellite_feed_json(tmp, &feed2) == 0);
    CHECK(count_substr(qc_sb_cstr(&feed2), "\"headline\":") == 2);
    qc_sb_free(&feed2);
    qc_sb_free(&feed);

    /* Feed is capped at 50 items. */
    for (int i = 0; i < 55; ++i) {
        char h[64];
        snprintf(h, sizeof(h), "Synthetic headline number %d", i);
        CHECK(qc_satellite_ingest(tmp, h, "test", NULL) == 0);
    }
    qc_sb_init(&feed);
    CHECK(qc_satellite_feed_json(tmp, &feed) == 0);
    CHECK(count_substr(qc_sb_cstr(&feed), "\"headline\":") == 50);
    CHECK(strstr(qc_sb_cstr(&feed), "Synthetic headline number 54") != NULL);
    qc_sb_free(&feed);
    cleanup_tmp(tmp);
}

static void test_time_machine_and_gauntlet(void) {
    const qc_tm_scenario_t *sc = qc_tm_scenario("2022_crypto_winter");
    CHECK(sc != NULL);
    CHECK(strcmp(sc->symbol, "BTC-USD") == 0);
    CHECK_NEAR(sc->threshold, -50.0, 1e-12);
    CHECK(qc_tm_scenario("2020_pandemic") != NULL);
    CHECK(qc_tm_scenario("baseline") != NULL);
    CHECK(qc_tm_scenario("nope") == NULL);

    char tmp[256];
    make_tmp(tmp, sizeof(tmp));
    CHECK(link_csv(tmp) == 0);

    qc_sb_t sb;
    qc_sb_init(&sb);
    CHECK(qc_time_machine_run_json(tmp, "nope", &sb) == 0);
    CHECK(strstr(qc_sb_cstr(&sb), "Unknown scenario") != NULL);
    qc_sb_free(&sb);

    qc_sb_init(&sb);
    CHECK(qc_time_machine_run_json(tmp, "baseline", &sb) == 0);
    const char *rep = qc_sb_cstr(&sb);
    CHECK(strstr(rep, "\"report_version\":2") != NULL);
    CHECK(strstr(rep, "\"scenario\":\"baseline\"") != NULL);
    CHECK(strstr(rep, "\"max_dd_pct\":") != NULL);
    CHECK(strstr(rep, "\"final_equity\":") != NULL);
    qc_sb_free(&sb);

    qc_sb_init(&sb);
    CHECK(qc_time_machine_report_json(tmp, &sb) == 0);
    CHECK(strstr(qc_sb_cstr(&sb), "\"scenario\":\"baseline\"") != NULL);
    qc_sb_free(&sb);

    qc_gauntlet_result_t g;
    CHECK(qc_gauntlet_evaluate(tmp, "Momentum", 1.2, 50, "SPY,QQQ", &g) == 0);
    CHECK(strcmp(g.strategy, "Momentum") == 0);
    CHECK(g.test_count >= 1 && g.test_count <= QC_GAUNTLET_MAX_TESTS);
    qc_sb_t gj;
    qc_sb_init(&gj);
    CHECK(qc_gauntlet_result_json(&g, &gj) == 0);
    CHECK(strstr(qc_sb_cstr(&gj), "\"strategy\":\"Momentum\"") != NULL);
    CHECK(strstr(qc_sb_cstr(&gj), "\"tests\":[") != NULL);
    CHECK(strstr(qc_sb_cstr(&gj), "\"verdict\":") != NULL);
    qc_sb_free(&gj);

    CHECK(qc_gauntlet_evaluate(tmp, "Weak", 0.1, 10, "SPY", &g) == 0);
    CHECK(g.approved == 0);
    CHECK(g.rejection_reason[0] != '\0');

    qc_sb_init(&gj);
    CHECK(qc_decay_health_json(&gj) == 0);
    CHECK(strstr(qc_sb_cstr(&gj), "\"status\":\"NO_DATA\"") != NULL);
    qc_sb_free(&gj);
    cleanup_tmp(tmp);
}

static void test_day_trading(void) {
    const double closes[16] = {10, 11, 10.5, 11.5, 12, 11.8, 12.5, 13.2,
                               12.9, 13.8, 14.1, 13.7, 14.5, 15.2, 14.8, 15.5};
    double rsi[16];
    CHECK(qc_wilder_rsi(closes, 16, 14, rsi) == 0);
    for (int i = 0; i < 13; ++i) CHECK(isnan(rsi[i]));
    CHECK_NEAR(rsi[13], 83.1509602437, 1e-6);
    CHECK_NEAR(rsi[14], 76.8407848994, 1e-6);
    CHECK_NEAR(rsi[15], 79.7385747223, 1e-6);

    qc_bar_t bars[16];
    memset(bars, 0, sizeof(bars));
    for (int i = 0; i < 16; ++i) {
        bars[i].high = closes[i] + 1.0;
        bars[i].low = closes[i] - 1.0;
        bars[i].close = closes[i];
    }
    double atr[16];
    CHECK(qc_wilder_atr(bars, 16, 14, atr) == 0);
    for (int i = 0; i < 13; ++i) CHECK(isnan(atr[i]));
    CHECK(isfinite(atr[13]) && atr[13] > 0.0);
    CHECK(isfinite(atr[14]) && atr[14] > 0.0);
    CHECK(isfinite(atr[15]) && atr[15] > 0.0);

    qc_bar_t gen1[QC_INTRADAY_MAX_BARS], gen2[QC_INTRADAY_MAX_BARS];
    size_t n1 = 0, n2 = 0;
    CHECK(qc_intraday_generate("SPY", "5m", "5d", gen1, QC_INTRADAY_MAX_BARS, &n1) == 0);
    CHECK(qc_intraday_generate("SPY", "5m", "5d", gen2, QC_INTRADAY_MAX_BARS, &n2) == 0);
    CHECK(n1 > 100 && n1 == n2);
    CHECK(memcmp(gen1, gen2, n1 * sizeof(qc_bar_t)) == 0);
    int ohlc_ok = 1;
    for (size_t i = 0; i < n1; ++i) {
        if (gen1[i].high < gen1[i].open || gen1[i].high < gen1[i].close ||
            gen1[i].low > gen1[i].open || gen1[i].low > gen1[i].close)
            ohlc_ok = 0;
        if (i > 0 && gen1[i].timestamp_ns <= gen1[i - 1].timestamp_ns) ohlc_ok = 0;
    }
    CHECK(ohlc_ok);
    CHECK(qc_intraday_generate("SPY", "5m", "5d", gen1, 10, &n1) == -1);

    qc_sb_t sb;
    qc_sb_init(&sb);
    CHECK(qc_intraday_analyze_json("SPY", "5m", "5d", "RISK-ON", 1, &sb) == 0);
    const char *an = qc_sb_cstr(&sb);
    CHECK(strstr(an, "\"symbol\":\"SPY\"") != NULL);
    CHECK(strstr(an, "\"dates\":[\"") != NULL);
    CHECK(strstr(an, "09:30\"") != NULL); /* full HH:MM timestamp, not truncated */
    CHECK(strstr(an, "\"rsi\":") != NULL);
    CHECK(strstr(an, "\"orb_high\":") != NULL);
    qc_sb_free(&sb);

    qc_sb_init(&sb);
    CHECK(qc_intraday_orb_backtest_json("SPY", "5m", &sb) == 0);
    const char *ob = qc_sb_cstr(&sb);
    CHECK(strstr(ob, "\"total_trades\":") != NULL);
    CHECK(strstr(ob, "\"final_equity\":") != NULL);
    CHECK(strstr(ob, "\"equity_curve\":[") != NULL);
    qc_sb_free(&sb);

    qc_sb_init(&sb);
    CHECK(qc_tactical_scan_json("SPY,QQQ", "RISK-ON", &sb) == 0);
    const char *sc = qc_sb_cstr(&sb);
    CHECK(strstr(sc, "\"alerts\":[") != NULL);
    CHECK(strstr(sc, "\"scanned\":2") != NULL);
    qc_sb_free(&sb);
}

static void write_synthetic_csv(const char *path, int seed) {
    FILE *f = fopen(path, "wb");
    if (f == NULL) return;
    fputs("Date,Open,High,Low,Close,Volume\n", f);
    for (int k = 0; k < 260; ++k) {
        const double x = 100.0 + 0.05 * k + 2.0 * sin(k * 0.2 + seed);
        const double sp = 0.9 * sin(k * 0.7 + seed) + 0.4 * sin(k * 0.13);
        const double close = seed == 0 ? x : 2.0 * x + sp;
        char date[16];
        time_t t = (time_t)1704067200 + (time_t)k * 86400;
        struct tm tm;
        gmtime_r(&t, &tm);
        strftime(date, sizeof(date), "%Y-%m-%d", &tm);
        fprintf(f, "%s,%.6f,%.6f,%.6f,%.6f,1000\n", date, close, close, close, close);
    }
    fclose(f);
}

static void test_hivemind_daemon(void) {
    char tmp[256];
    make_tmp(tmp, sizeof(tmp));
    CHECK(qc_hivemind_daemon_step(tmp) == 0); /* no CSVs: no-op, no crash */

    char dir[512];
    snprintf(dir, sizeof(dir), "%s/csv", tmp);
    CHECK(mkdir(dir, 0755) == 0);
    snprintf(dir, sizeof(dir), "%s/csv/equities", tmp);
    CHECK(mkdir(dir, 0755) == 0);
    char p1[600], p2[600];
    snprintf(p1, sizeof(p1), "%s/csv/equities/SPY.csv", tmp);
    snprintf(p2, sizeof(p2), "%s/csv/equities/GLD.csv", tmp);
    write_synthetic_csv(p1, 0);
    write_synthetic_csv(p2, 1);

    qc_statarb_pair_t pairs[8];
    const int n = qc_statarb_scan_pairs(tmp, pairs, 8);
    CHECK(n >= 1 && n <= 8);
    for (int i = 0; i < n; ++i) {
        CHECK(pairs[i].pair[0] != '\0');
        CHECK(isfinite(pairs[i].beta));
        CHECK(isfinite(pairs[i].half_life));
    }
    CHECK(qc_hivemind_daemon_step(tmp) == 0);
    char path[512];
    struct stat st;
    snprintf(path, sizeof(path), "%s/stat_arb_ui.json", tmp);
    CHECK(stat(path, &st) == 0);
    snprintf(path, sizeof(path), "%s/hivemind_ui.json", tmp);
    CHECK(stat(path, &st) == 0);
    snprintf(path, sizeof(path), "%s/hivemind.dat", tmp);
    CHECK(stat(path, &st) == 0);

    FILE *f = fopen(path, "rb");
    CHECK(f != NULL);
    if (f != NULL) {
        fseek(f, 0, SEEK_END);
        CHECK(ftell(f) == 605);
        fclose(f);
    }
    cleanup_tmp(tmp);
}

static void test_seed_guard(void) {
    char tmp[256];
    make_tmp(tmp, sizeof(tmp));
    /* Fresh CSV keeps data age at 0 so boot counting can be tested alone. */
    char fresh[512];
    snprintf(fresh, sizeof(fresh), "%s/fresh.csv", tmp);
    FILE *ff = fopen(fresh, "wb");
    CHECK(ff != NULL);
    if (ff != NULL) {
        fputs("Date,Close\n2026-01-01,1\n", ff);
        fclose(ff);
    }
    char meta[512];
    snprintf(meta, sizeof(meta), "%s/.seed_meta.json", tmp);
    qc_seed_status_t st;
    CHECK(qc_seed_check(meta, tmp, 0, &st) == 0);
    CHECK(st.boot_count == 1);
    int boots = 0, reseeds = 0;
    CHECK(qc_seed_read_meta(meta, &boots, &reseeds) == 0);
    CHECK(boots == 1);
    CHECK(reseeds == 0);
    CHECK(qc_seed_check(meta, tmp, 1, &st) == 0);
    CHECK(st.needs_reseed == 1);
    CHECK(st.boot_count == 2);
    CHECK(strstr(st.reasons, "FORCED") != NULL);
    CHECK(qc_seed_read_meta(meta, &boots, &reseeds) == 0);
    /* Reseed resets boot_count to 0 and increments reseed_count. */
    CHECK(boots == 0);
    CHECK(reseeds == 1);
    cleanup_tmp(tmp);
}

static int add_hdr(qc_http_request_t *req, const char *name, const char *value) {
    if (req->n_headers >= QC_HTTP_MAX_HEADERS) return -1;
    snprintf(req->headers[req->n_headers].name, sizeof(req->headers[0].name), "%s", name);
    snprintf(req->headers[req->n_headers].value, sizeof(req->headers[0].value), "%s", value);
    req->n_headers++;
    return 0;
}

static void test_security(void) {
    CHECK(qc_security_is_loopback_ip("127.0.0.1"));
    CHECK(qc_security_is_loopback_ip("127.0.0.2"));
    CHECK(qc_security_is_loopback_ip("::1"));
    CHECK(qc_security_is_loopback_ip("::ffff:127.0.0.1"));
    CHECK(!qc_security_is_loopback_ip("10.0.0.1"));
    CHECK(!qc_security_is_loopback_ip(""));
    CHECK(qc_security_token_equal("abc", "abc"));
    CHECK(!qc_security_token_equal("abc", "abd"));
    CHECK(!qc_security_token_equal("abc", "abcd"));
    CHECK(!qc_security_token_equal(NULL, NULL));

    qc_http_request_t req;
    memset(&req, 0, sizeof(req));
    add_hdr(&req, "host", "127.0.0.1:8000");
    CHECK(qc_security_same_origin(&req) == 1);
    add_hdr(&req, "origin", "http://127.0.0.1:8000");
    CHECK(qc_security_same_origin(&req) == 1);
    req.n_headers = 1;
    add_hdr(&req, "origin", "http://evil.example");
    CHECK(qc_security_same_origin(&req) == 0);
    char err[256] = "";
    CHECK(qc_security_check_control(&req, err, sizeof(err)) == -1);
    CHECK(strstr(err, "Cross-origin control request blocked") != NULL);

    memset(&req, 0, sizeof(req));
    add_hdr(&req, "host", "127.0.0.1:8000");
    snprintf(req.client_ip, sizeof(req.client_ip), "127.0.0.1");
    unsetenv("QUANTCORE_CONTROL_TOKEN");
    CHECK(qc_security_check_control(&req, err, sizeof(err)) == 0);

    /* Forwarding header marks a proxied request: loopback no longer trusted. */
    add_hdr(&req, "x-forwarded-for", "203.0.113.9");
    CHECK(qc_security_check_control(&req, err, sizeof(err)) == -1);
    CHECK(strstr(err, "local-only") != NULL);

    /* Token grants remote control when set. */
    setenv("QUANTCORE_CONTROL_TOKEN", "s3cret", 1);
    snprintf(req.client_ip, sizeof(req.client_ip), "203.0.113.9");
    add_hdr(&req, "x-quantcore-token", "wrong");
    CHECK(qc_security_check_control(&req, err, sizeof(err)) == -1);
    req.n_headers--;
    add_hdr(&req, "x-quantcore-token", "s3cret");
    CHECK(qc_security_check_control(&req, err, sizeof(err)) == 0);
    unsetenv("QUANTCORE_CONTROL_TOKEN");
}

int main(void) {
    test_macro();
    test_alt_data();
    test_time_machine_and_gauntlet();
    test_day_trading();
    test_hivemind_daemon();
    test_seed_guard();
    test_security();
    printf("test_phase7: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
