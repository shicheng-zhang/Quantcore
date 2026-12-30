/* Small deterministic xorshift64* RNG and helpers for the Nexus engine. */
#ifndef NEXUS_RNG_H
#define NEXUS_RNG_H

#include <math.h>
#include <stdint.h>

static inline uint64_t nexus_rng_next(uint64_t *s) {
    uint64_t x = *s;
    if (x == 0) x = 0x9E3779B97F4A7C15ULL;
    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    *s = x;
    return x * 0x2545F4914F6CDD1DULL;
}

static inline double nexus_rng_uniform(uint64_t *s) {
    return (double)(nexus_rng_next(s) >> 11) * (1.0 / 9007199254740992.0);
}

static inline double nexus_rng_normal(uint64_t *s) {
    double u1 = nexus_rng_uniform(s);
    if (u1 < 1e-12) u1 = 1e-12;
    const double u2 = nexus_rng_uniform(s);
    return sqrt(-2.0 * log(u1)) * cos(6.28318530717958647692 * u2);
}

#endif /* NEXUS_RNG_H */
