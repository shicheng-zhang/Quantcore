#include "nexus/hivemind.h"

#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static void store_double(unsigned char *base, size_t offset, double v) {
    memcpy(base + offset, &v, sizeof(v));
}

static double load_double(const unsigned char *base, size_t offset) {
    double v;
    memcpy(&v, base + offset, sizeof(v));
    return v;
}

static void store_u64(unsigned char *base, size_t offset, uint64_t v) {
    memcpy(base + offset, &v, sizeof(v));
}

static uint64_t load_u64(const unsigned char *base, size_t offset) {
    uint64_t v;
    memcpy(&v, base + offset, sizeof(v));
    return v;
}

static void store_u32(unsigned char *base, size_t offset, uint32_t v) {
    memcpy(base + offset, &v, sizeof(v));
}

static uint32_t load_u32(const unsigned char *base, size_t offset) {
    uint32_t v;
    memcpy(&v, base + offset, sizeof(v));
    return v;
}

int nexus_hivemind_open(nexus_hivemind_t *hm, const char *path) {
    if (hm == NULL || path == NULL) return -1;
    memset(hm, 0, sizeof(*hm));
    hm->fd = open(path, O_RDWR | O_CREAT, 0644);
    if (hm->fd < 0) return -1;
    if (ftruncate(hm->fd, (off_t)sizeof(HiveMindState)) != 0) {
        close(hm->fd);
        hm->fd = -1;
        return -1;
    }
    void *p = mmap(NULL, sizeof(HiveMindState), PROT_READ | PROT_WRITE, MAP_SHARED, hm->fd, 0);
    if (p == MAP_FAILED) {
        close(hm->fd);
        hm->fd = -1;
        return -1;
    }
    hm->state = (HiveMindState *)p;
    hm->size = sizeof(HiveMindState);
    hm->mapped = 1;
    return 0;
}

void nexus_hivemind_close(nexus_hivemind_t *hm) {
    if (hm == NULL) return;
    if (hm->mapped && hm->state != NULL) munmap(hm->state, hm->size);
    if (hm->fd >= 0) close(hm->fd);
    memset(hm, 0, sizeof(*hm));
    hm->fd = -1;
}

int nexus_hivemind_publish_weights(nexus_hivemind_t *hm, uint64_t py_timestamp, uint32_t n_assets,
                                   const char *const *symbols, const double *weights,
                                   double regime_vol) {
    if (hm == NULL || !hm->mapped || hm->state == NULL || symbols == NULL || weights == NULL) return -1;
    if (n_assets > HIVEMIND_MAX_ASSETS) n_assets = HIVEMIND_MAX_ASSETS;
    unsigned char *base = (unsigned char *)hm->state;
    const uint64_t seq = load_u64(base, __builtin_offsetof(HiveMindState, sequence));
    store_u64(base, __builtin_offsetof(HiveMindState, py_timestamp), py_timestamp);
    store_u32(base, __builtin_offsetof(HiveMindState, num_assets), n_assets);
    memset(hm->state->symbols, 0, sizeof(hm->state->symbols));
    for (uint32_t i = 0; i < n_assets; ++i)
        snprintf(hm->state->symbols[i], HIVEMIND_SYMBOL_LEN, "%s", symbols[i]);
    for (uint32_t i = 0; i < HIVEMIND_MAX_ASSETS; ++i) {
        const double w = i < n_assets ? weights[i] : 0.0;
        store_double(base, __builtin_offsetof(HiveMindState, target_weights) + i * sizeof(double), w);
    }
    store_double(base, __builtin_offsetof(HiveMindState, regime_vol), regime_vol);
    __atomic_store_n(&hm->state->sequence, seq + 1, __ATOMIC_RELEASE);
    return 0;
}

void nexus_hivemind_read(nexus_hivemind_t *hm, HiveMindState *out) {
    if (out == NULL) return;
    memset(out, 0, sizeof(*out));
    if (hm == NULL || !hm->mapped || hm->state == NULL) return;
    unsigned char *dst = (unsigned char *)out;
    const unsigned char *src = (const unsigned char *)hm->state;
    /* Copy the fixed prefix and the feedback section field by field; packed
     * fields are unaligned, so plain memcpy keeps this portable. */
    store_u64(dst, __builtin_offsetof(HiveMindState, sequence),
              __atomic_load_n(&hm->state->sequence, __ATOMIC_ACQUIRE));
    memcpy(dst + 8, src + 8, 500);
    memcpy(dst + 508, src + 508, 49);
    store_u64(dst, __builtin_offsetof(HiveMindState, cpp_timestamp),
              load_u64(src, __builtin_offsetof(HiveMindState, cpp_timestamp)));
    store_double(dst, __builtin_offsetof(HiveMindState, portfolio_value),
                 load_double(src, __builtin_offsetof(HiveMindState, portfolio_value)));
    store_double(dst, __builtin_offsetof(HiveMindState, total_slippage),
                 load_double(src, __builtin_offsetof(HiveMindState, total_slippage)));
    store_double(dst, __builtin_offsetof(HiveMindState, realized_pnl),
                 load_double(src, __builtin_offsetof(HiveMindState, realized_pnl)));
    store_u32(dst, __builtin_offsetof(HiveMindState, orders_sent),
              load_u32(src, __builtin_offsetof(HiveMindState, orders_sent)));
    store_u32(dst, __builtin_offsetof(HiveMindState, orders_filled),
              load_u32(src, __builtin_offsetof(HiveMindState, orders_filled)));
    store_double(dst, __builtin_offsetof(HiveMindState, simulated_pnl),
                 load_double(src, __builtin_offsetof(HiveMindState, simulated_pnl)));
}

void nexus_hivemind_add_slippage(nexus_hivemind_t *hm, double slippage_usd, uint32_t orders) {
    if (hm == NULL || !hm->mapped || hm->state == NULL) return;
    unsigned char *base = (unsigned char *)hm->state;
    const size_t off_slip = __builtin_offsetof(HiveMindState, total_slippage);
    const size_t off_real = __builtin_offsetof(HiveMindState, realized_pnl);
    const size_t off_sent = __builtin_offsetof(HiveMindState, orders_sent);
    const size_t off_filled = __builtin_offsetof(HiveMindState, orders_filled);
    store_double(base, off_slip, load_double(base, off_slip) + slippage_usd);
    store_double(base, off_real, load_double(base, off_real) - slippage_usd);
    store_u32(base, off_sent, load_u32(base, off_sent) + orders);
    store_u32(base, off_filled, load_u32(base, off_filled) + orders);
    store_u64(base, __builtin_offsetof(HiveMindState, cpp_timestamp), (uint64_t)time(NULL));
}

void nexus_hivemind_add_simulated_pnl(nexus_hivemind_t *hm, double pnl, uint32_t orders) {
    if (hm == NULL || !hm->mapped || hm->state == NULL) return;
    unsigned char *base = (unsigned char *)hm->state;
    const size_t off_sim = __builtin_offsetof(HiveMindState, simulated_pnl);
    const size_t off_sent = __builtin_offsetof(HiveMindState, orders_sent);
    const size_t off_filled = __builtin_offsetof(HiveMindState, orders_filled);
    store_double(base, off_sim, load_double(base, off_sim) + pnl);
    store_u32(base, off_sent, load_u32(base, off_sent) + orders);
    store_u32(base, off_filled, load_u32(base, off_filled) + orders);
    store_u64(base, __builtin_offsetof(HiveMindState, cpp_timestamp), (uint64_t)time(NULL));
}

void nexus_hivemind_set_portfolio_value(nexus_hivemind_t *hm, double value) {
    if (hm == NULL || !hm->mapped || hm->state == NULL) return;
    unsigned char *base = (unsigned char *)hm->state;
    store_double(base, __builtin_offsetof(HiveMindState, portfolio_value), value);
}
