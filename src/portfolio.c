#include "quantcore/portfolio.h"

#include <math.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    int items[QC_HRP_MAX_ASSETS];
    size_t len;
} hrp_group_t;

static double cluster_variance(const double *cov, size_t n_assets, const int *items,
                               size_t n_items) {
    double w[QC_HRP_MAX_ASSETS];
    bool degenerate = false;
    for (size_t i = 0; i < n_items; ++i) {
        const double v = cov[(size_t)items[i] * n_assets + (size_t)items[i]];
        if (!isfinite(v) || v <= 1e-12) degenerate = true;
    }
    if (degenerate) {
        for (size_t i = 0; i < n_items; ++i) w[i] = 1.0 / (double)n_items;
    } else {
        double sum_inv = 0.0;
        for (size_t i = 0; i < n_items; ++i) {
            const double v = cov[(size_t)items[i] * n_assets + (size_t)items[i]];
            double inv = 1.0 / v;
            if (!isfinite(inv) || inv <= 0.0) inv = 0.0;
            w[i] = inv;
            sum_inv += inv;
        }
        if (sum_inv <= 1e-12) {
            for (size_t i = 0; i < n_items; ++i) w[i] = 1.0 / (double)n_items;
        } else {
            for (size_t i = 0; i < n_items; ++i) w[i] /= sum_inv;
        }
    }
    double total = 0.0;
    for (size_t a = 0; a < n_items; ++a) {
        for (size_t b = 0; b < n_items; ++b) {
            total += w[a] * w[b] * cov[(size_t)items[a] * n_assets + (size_t)items[b]];
        }
    }
    return total;
}

static void expand_leaf(int id, const int *link_a, const int *link_b, size_t n, int *out,
                        size_t *count) {
    if ((size_t)id < n) {
        out[(*count)++] = id;
        return;
    }
    const size_t row = (size_t)id - n;
    expand_leaf(link_a[row], link_a, link_b, n, out, count);
    expand_leaf(link_b[row], link_a, link_b, n, out, count);
}

int qc_hrp_optimize(const double *prices, size_t n_obs, size_t n_assets, qc_hrp_result_t *out) {
    if (prices == NULL || out == NULL) return -1;
    if (n_assets < 2 || n_assets > QC_HRP_MAX_ASSETS || n_obs < 3) return -1;
    memset(out, 0, sizeof(*out));
    out->n_assets = n_assets;

    const size_t n = n_assets;
    const size_t n_ret = n_obs - 1;
    double *returns = malloc(n_ret * n * sizeof(double));
    double *mean = calloc(n, sizeof(double));
    double *cov = calloc(n * n, sizeof(double));
    double *corr = calloc(n * n, sizeof(double));
    const size_t max_nodes = 2 * n - 1;
    double *D = calloc(max_nodes * max_nodes, sizeof(double));
    int *link_a = calloc(n - 1, sizeof(int));
    int *link_b = calloc(n - 1, sizeof(int));
    double *w = malloc(n * sizeof(double));
    hrp_group_t *cur = calloc(2 * n, sizeof(hrp_group_t));
    hrp_group_t *next = calloc(2 * n, sizeof(hrp_group_t));
    int rc = -1;
    if (returns == NULL || mean == NULL || cov == NULL || corr == NULL || D == NULL ||
        link_a == NULL || link_b == NULL || w == NULL || cur == NULL || next == NULL) {
        goto cleanup;
    }

    for (size_t t = 0; t < n_ret; ++t) {
        for (size_t j = 0; j < n; ++j) {
            const double r = prices[(t + 1) * n + j] / prices[t * n + j] - 1.0;
            returns[t * n + j] = r;
            mean[j] += r;
        }
    }
    for (size_t j = 0; j < n; ++j) mean[j] /= (double)n_ret;

    for (size_t a = 0; a < n; ++a) {
        for (size_t b = 0; b < n; ++b) {
            double s = 0.0;
            for (size_t t = 0; t < n_ret; ++t) {
                s += (returns[t * n + a] - mean[a]) * (returns[t * n + b] - mean[b]);
            }
            cov[a * n + b] = s / (double)(n_ret - 1);
        }
    }
    for (size_t a = 0; a < n; ++a) {
        for (size_t b = 0; b < n; ++b) {
            if (a == b) {
                corr[a * n + b] = 1.0;
            } else if (cov[a * n + a] > 0.0 && cov[b * n + b] > 0.0) {
                const double c = cov[a * n + b] / sqrt(cov[a * n + a] * cov[b * n + b]);
                corr[a * n + b] = isfinite(c) ? c : 0.0;
            } else {
                corr[a * n + b] = 0.0;
            }
        }
    }

    for (size_t a = 0; a < n; ++a) {
        for (size_t b = 0; b < n; ++b) {
            double v = 0.5 * (1.0 - corr[a * n + b]);
            if (v < 0.0) v = 0.0;
            D[a * max_nodes + b] = sqrt(v);
        }
    }

    /* Single-linkage clustering (same merge order as SciPy's method='single'). */
    int active[QC_HRP_MAX_ASSETS];
    size_t n_active = n;
    size_t members[2 * QC_HRP_MAX_ASSETS];
    for (size_t i = 0; i < n; ++i) {
        active[i] = (int)i;
        members[i] = 1;
    }
    size_t next_id = n;
    for (size_t step = 0; step < n - 1; ++step) {
        double best_d = 0.0;
        size_t best_ai = 0, best_bi = 0;
        bool found = false;
        for (size_t ai = 0; ai < n_active; ++ai) {
            for (size_t bi = ai + 1; bi < n_active; ++bi) {
                const double d = D[(size_t)active[ai] * max_nodes + (size_t)active[bi]];
                if (!found || d < best_d) {
                    found = true;
                    best_d = d;
                    best_ai = ai;
                    best_bi = bi;
                }
            }
        }
        const int a = active[best_ai];
        const int b = active[best_bi];
        link_a[step] = a;
        link_b[step] = b;
        const size_t new_id = next_id++;
        members[new_id] = members[a] + members[b];
        for (size_t k = 0; k < n_active; ++k) {
            const int kid = active[k];
            if (kid == a || kid == b) continue;
            const double da = D[(size_t)a * max_nodes + (size_t)kid];
            const double db = D[(size_t)b * max_nodes + (size_t)kid];
            D[new_id * max_nodes + (size_t)kid] = da < db ? da : db;
            D[(size_t)kid * max_nodes + new_id] = D[new_id * max_nodes + (size_t)kid];
        }
        size_t out_i = 0;
        for (size_t k = 0; k < n_active; ++k) {
            const int kid = active[k];
            if (kid != a && kid != b) active[out_i++] = kid;
        }
        active[out_i++] = (int)new_id;
        n_active = out_i;
    }

    /* Quasi-diagonal leaf order. */
    size_t leaf_count = 0;
    expand_leaf(link_a[n - 2], link_a, link_b, n, out->clusters, &leaf_count);
    expand_leaf(link_b[n - 2], link_a, link_b, n, out->clusters, &leaf_count);
    bool bad_order = leaf_count != n;
    for (size_t i = 0; i < n && !bad_order; ++i) {
        if (out->clusters[i] < 0 || (size_t)out->clusters[i] >= n) bad_order = true;
        for (size_t j = i + 1; j < n && !bad_order; ++j) {
            if (out->clusters[i] == out->clusters[j]) bad_order = true;
        }
    }
    if (bad_order) {
        for (size_t i = 0; i < n; ++i) out->clusters[i] = (int)i;
    }

    /* Recursive bisection. */
    for (size_t i = 0; i < n; ++i) w[i] = 1.0;
    cur[0].len = n;
    for (size_t i = 0; i < n; ++i) cur[0].items[i] = out->clusters[i];
    size_t n_cur = 1;
    while (n_cur > 0) {
        size_t n_next = 0;
        for (size_t g = 0; g < n_cur; ++g) {
            const size_t len = cur[g].len;
            if (len > 1) {
                const size_t mid = len / 2;
                hrp_group_t *left = &next[n_next++];
                hrp_group_t *right = &next[n_next++];
                left->len = mid;
                right->len = len - mid;
                for (size_t i = 0; i < mid; ++i) left->items[i] = cur[g].items[i];
                for (size_t i = 0; i < len - mid; ++i) right->items[i] = cur[g].items[mid + i];
            }
        }
        n_cur = n_next;
        hrp_group_t *tmp = cur;
        cur = next;
        next = tmp;
        for (size_t i = 0; i + 1 < n_cur; i += 2) {
            const hrp_group_t *left = &cur[i];
            const hrp_group_t *right = &cur[i + 1];
            const double var_left = cluster_variance(cov, n, left->items, left->len);
            const double var_right = cluster_variance(cov, n, right->items, right->len);
            double alpha;
            if (var_left + var_right > 0.0 && isfinite(var_left) && isfinite(var_right)) {
                alpha = 1.0 - var_left / (var_left + var_right);
            } else {
                alpha = 0.5;
            }
            for (size_t k = 0; k < left->len; ++k) w[left->items[k]] *= alpha;
            for (size_t k = 0; k < right->len; ++k) w[right->items[k]] *= (1.0 - alpha);
        }
    }

    for (size_t i = 0; i < n; ++i) out->weights[i] = w[i];
    rc = 0;

cleanup:
    free(returns);
    free(mean);
    free(cov);
    free(corr);
    free(D);
    free(link_a);
    free(link_b);
    free(w);
    free(cur);
    free(next);
    return rc;
}
