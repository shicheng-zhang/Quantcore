#include "quantcore/backtester.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

int qc_backtest_cross_sectional_momentum(const double *prices, size_t n_days, size_t n_assets,
                                         int lookback, double slippage_bps, double *out_equity,
                                         double *out_drawdown, qc_backtest_metrics_t *out) {
    if (prices == NULL || out == NULL) return -1;
    if (n_assets < 2 || lookback < 1 || n_days <= (size_t)lookback) return -1;

    const size_t na = n_assets, nd = n_days, lb = (size_t)lookback;
    const size_t cells = nd * na;
    double *weights = calloc(cells, sizeof(double));
    double *daily_ret = malloc(cells * sizeof(double));
    double *turnover = calloc(nd, sizeof(double));
    double *net_ret = calloc(nd, sizeof(double));
    double *equity = malloc(nd * sizeof(double));
    double *drawdown = malloc(nd * sizeof(double));
    int *order = malloc(na * sizeof(int));
    double *mom = malloc(na * sizeof(double));
    int rc = -1;
    if (weights == NULL || daily_ret == NULL || turnover == NULL || net_ret == NULL ||
        equity == NULL || drawdown == NULL || order == NULL || mom == NULL) {
        goto cleanup;
    }

    for (size_t j = 0; j < na; ++j) daily_ret[j] = 0.0;
    for (size_t i = 1; i < nd; ++i) {
        for (size_t j = 0; j < na; ++j) {
            daily_ret[i * na + j] = prices[i * na + j] / prices[(i - 1) * na + j] - 1.0;
        }
    }

    const size_t n_leg = (na / 4) > 1 ? (na / 4) : 1;
    const double leg_weight = 1.0 / (double)n_leg;
    for (size_t i = lb; i < nd; ++i) {
        for (size_t j = 0; j < na; ++j) {
            mom[j] = prices[i * na + j] / prices[(i - lb) * na + j] - 1.0;
            order[j] = (int)j;
        }
        /* Stable insertion sort by momentum ascending (ties keep asset order). */
        for (size_t a = 1; a < na; ++a) {
            const int key = order[a];
            const double key_mom = mom[key];
            size_t b = a;
            while (b > 0 && mom[order[b - 1]] > key_mom) {
                order[b] = order[b - 1];
                --b;
            }
            order[b] = key;
        }
        for (size_t k = 0; k < n_leg; ++k) {
            weights[i * na + (size_t)order[k]] = -leg_weight;
            weights[i * na + (size_t)order[na - 1 - k]] = leg_weight;
        }
    }

    for (size_t i = 1; i < nd; ++i) {
        double to = 0.0, strat = 0.0;
        for (size_t j = 0; j < na; ++j) {
            to += fabs(weights[i * na + j] - weights[(i - 1) * na + j]);
            strat += weights[(i - 1) * na + j] * daily_ret[i * na + j];
        }
        turnover[i] = to / 2.0;
        net_ret[i] = strat - turnover[i] * (slippage_bps / 10000.0);
    }

    double eq = 1.0, peak = 1.0;
    for (size_t i = 0; i < nd; ++i) {
        eq *= (1.0 + net_ret[i]);
        if (eq > peak) peak = eq;
        equity[i] = eq;
        drawdown[i] = (eq - peak) / peak;
    }

    const double total_return = equity[nd - 1] / equity[0] - 1.0;
    double cagr;
    if (total_return <= -1.0) {
        cagr = -1.0;
    } else if (nd >= 30) {
        cagr = pow(1.0 + total_return, 252.0 / (double)nd) - 1.0;
    } else {
        cagr = total_return;
    }

    const size_t count = nd - lb;
    double mean = 0.0;
    for (size_t i = lb; i < nd; ++i) mean += net_ret[i];
    mean /= (double)count;
    double var = 0.0;
    for (size_t i = lb; i < nd; ++i) {
        const double d = net_ret[i] - mean;
        var += d * d;
    }
    var /= (double)count;
    const double std = sqrt(var);
    const double sharpe = std > 0.0 ? (mean / std) * sqrt(252.0) : 0.0;

    double max_dd = drawdown[0];
    double avg_turnover = 0.0;
    for (size_t i = 0; i < nd; ++i) {
        if (drawdown[i] < max_dd) max_dd = drawdown[i];
    }
    for (size_t i = lb; i < nd; ++i) avg_turnover += turnover[i];
    avg_turnover /= (double)count;

    out->total_return = total_return;
    out->cagr = cagr;
    out->sharpe = sharpe;
    out->max_dd = max_dd;
    out->avg_daily_turnover = avg_turnover;
    if (out_equity != NULL) memcpy(out_equity, equity, nd * sizeof(double));
    if (out_drawdown != NULL) memcpy(out_drawdown, drawdown, nd * sizeof(double));
    rc = 0;

cleanup:
    free(weights);
    free(daily_ret);
    free(turnover);
    free(net_ret);
    free(equity);
    free(drawdown);
    free(order);
    free(mom);
    return rc;
}
