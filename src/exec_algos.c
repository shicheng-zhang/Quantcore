#include "quantcore/exec_algos.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

static double py_round2(double x) {
    if (!isfinite(x)) return x;
    return rint(x * 100.0) / 100.0;
}

static double clampd(double x, double lo, double hi) {
    if (x < lo) return lo;
    if (x > hi) return hi;
    return x;
}

int qc_exec_simulate(const char *symbol, long total_shares, const char *algo,
                     const double *prices, const double *volumes, size_t n,
                     qc_exec_result_t *out) {
    if (symbol == NULL || algo == NULL || prices == NULL || volumes == NULL || out == NULL || n == 0)
        return -1;
    if (total_shares < 0) return -1;
    if (strcmp(algo, "MARKET") != 0 && strcmp(algo, "TWAP") != 0 && strcmp(algo, "VWAP") != 0)
        return -1;
    memset(out, 0, sizeof(*out));
    snprintf(out->symbol, sizeof(out->symbol), "%s", symbol);
    snprintf(out->algo, sizeof(out->algo), "%s", algo);
    out->target_shares = total_shares;

    double total_vol = 0.0, pv = 0.0;
    for (size_t i = 0; i < n; ++i) {
        if (!isfinite(prices[i]) || prices[i] <= 0.0) return -1;
        if (volumes[i] < 0.0) return -1;
        total_vol += volumes[i];
        pv += prices[i] * volumes[i];
    }
    if (total_vol <= 0.0) return -1;
    const double benchmark_vwap = pv / total_vol;
    out->benchmark_vwap = benchmark_vwap;

    /* Realized volatility from percentage returns (sample std, 78 bars/day). */
    double sigma = 0.02;
    if (n > 6) {
        const size_t count = n - 1;
        double sum = 0.0;
        for (size_t i = 1; i < n; ++i) sum += prices[i] / prices[i - 1] - 1.0;
        const double mean = sum / (double)count;
        double sq = 0.0;
        for (size_t i = 1; i < n; ++i) {
            const double r = prices[i] / prices[i - 1] - 1.0 - mean;
            sq += r * r;
        }
        sigma = sqrt(sq / (double)(count - 1)) * sqrt(78.0);
    }
    sigma = clampd(sigma, 0.005, 0.10);
    double adv = total_vol / (double)n * 78.0;
    if (adv < 1000.0) adv = 1000.0;
    const double eta = 0.15;
    const double last_price = prices[n - 1];

    double market_slip = eta * sigma * sqrt((double)total_shares / adv) * 10000.0;
    market_slip = clampd(market_slip * 3.0, 1.0, 50.0);
    const double market_exec_price = last_price * (1.0 + market_slip / 10000.0);
    const double market_slippage_bps =
        (market_exec_price - benchmark_vwap) / benchmark_vwap * 10000.0;
    out->market_slippage_bps = py_round2(market_slippage_bps);

    long executed = 0;
    double sum_exec = 0.0;
    double avg_exec = 0.0;
    double simulated_slippage = 0.0;
    double last_exec = 0.0;
    int have_exec = 0;

    if (strcmp(algo, "MARKET") == 0) {
        executed = total_shares;
        out->avg_execution_price = total_shares > 0 ? market_exec_price : 0.0;
        simulated_slippage = market_slippage_bps;
    } else if (strcmp(algo, "TWAP") == 0) {
        const int slices = 10;
        const long shares_per_slice = total_shares / slices;
        const long remainder = total_shares % slices;
        for (int i = 0; i < slices; ++i) {
            int idx = (int)((double)i * ((double)n / (double)slices));
            if (idx >= (int)n) idx = (int)n - 1;
            const long q = shares_per_slice + (i < remainder ? 1 : 0);
            double slip = eta * sigma * sqrt((double)q / adv) * 10000.0;
            slip = clampd(slip * 1.2, 0.8, 30.0);
            const double exec_price = prices[idx] * (1.0 + slip / 10000.0);
            if (q > 0) {
                sum_exec += exec_price * (double)q;
                executed += q;
                have_exec = 1;
            }
        }
        avg_exec = have_exec ? sum_exec / (double)executed : last_price;
        out->avg_execution_price = have_exec ? sum_exec / (double)executed : 0.0;
        simulated_slippage = (avg_exec - benchmark_vwap) / benchmark_vwap * 10000.0;
    } else {
        const int slices = 10;
        const size_t step = n / (size_t)slices;
        long remainder_shares = total_shares;
        for (int i = 0; i < slices; ++i) {
            double vol_chunk = 0.0;
            if (i == slices - 1) {
                for (size_t k = (size_t)(i * (int)step); k < n; ++k) vol_chunk += volumes[k];
            } else {
                const size_t start = (size_t)(i * (int)step);
                const size_t end = start + step;
                for (size_t k = start; k < end && k < n; ++k) vol_chunk += volumes[k];
            }
            const double participation = total_vol > 0.0 ? vol_chunk / total_vol : 1.0 / (double)slices;
            long shares_to_buy;
            if (i == slices - 1) {
                shares_to_buy = remainder_shares;
            } else {
                shares_to_buy = (long)rint((double)total_shares * participation);
                const long cap = remainder_shares - (slices - i - 1);
                if (shares_to_buy > cap) shares_to_buy = cap;
                if (shares_to_buy < 0) shares_to_buy = 0;
            }
            remainder_shares -= shares_to_buy;
            size_t idx = (size_t)i * step + step / 2;
            if (idx >= n) idx = n - 1;
            double slip = eta * sigma * sqrt((double)(shares_to_buy > 1 ? shares_to_buy : 1) / adv) * 10000.0;
            slip = clampd(slip * 0.43, 0.5, 20.0);
            const double exec_price = prices[idx] * (1.0 + slip / 10000.0);
            if (shares_to_buy > 0) {
                sum_exec += exec_price * (double)shares_to_buy;
                executed += shares_to_buy;
                last_exec = exec_price;
                have_exec = 1;
            }
        }
        if (executed < total_shares) {
            const long pad = total_shares - executed;
            const double pad_price = have_exec ? last_exec : last_price;
            sum_exec += pad_price * (double)pad;
            executed = total_shares;
        } else if (executed > total_shares) {
            const long excess = executed - total_shares;
            sum_exec -= last_exec * (double)excess;
            executed = total_shares;
        }
        avg_exec = executed > 0 ? sum_exec / (double)executed : last_price;
        out->avg_execution_price = executed > 0 ? sum_exec / (double)executed : 0.0;
        simulated_slippage = (avg_exec - benchmark_vwap) / benchmark_vwap * 10000.0;
    }

    out->executed_shares = executed;
    out->slippage_bps = py_round2(simulated_slippage);
    if (strcmp(algo, "MARKET") != 0) {
        out->savings_vs_market =
            py_round2((market_slippage_bps - simulated_slippage) *
                      ((double)total_shares * benchmark_vwap) / 10000.0);
    } else {
        out->savings_vs_market = 0.0;
    }
    return 0;
}
