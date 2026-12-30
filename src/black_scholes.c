#include "quantcore/black_scholes.h"

#include <math.h>
#include <stddef.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static double norm_cdf(double x) {
    return 0.5 * erfc(-x / sqrt(2.0));
}

static double norm_pdf(double x) {
    return exp(-0.5 * x * x) / sqrt(2.0 * M_PI);
}

/* Returns 0 on valid inputs, -1 otherwise; clamps T <= 0 to one minute. */
static int validate_and_clamp(double S, double K, double T, double sigma, double *T_out) {
    if (S <= 0.0 || K <= 0.0 || sigma <= 0.0) return -1;
    if (!(T > 0.0)) T = 1.0 / (365.0 * 24.0 * 60.0);
    *T_out = T;
    return 0;
}

int qc_bs_price(double S, double K, double T, double r, double sigma, qc_option_type_t type,
                double *out) {
    if (out == NULL) return -1;
    if (type != QC_OPT_CALL && type != QC_OPT_PUT) return -1;
    if (validate_and_clamp(S, K, T, sigma, &T) != 0) return -1;

    if (T < 1e-7) {
        const double disc = exp(-r * T);
        *out = type == QC_OPT_CALL ? fmax(0.0, S - K * disc) : fmax(0.0, K * disc - S);
        return 0;
    }
    const double sqrt_t = sqrt(T);
    const double d1 = (log(S / K) + (r + 0.5 * sigma * sigma) * T) / (sigma * sqrt_t);
    const double d2 = d1 - sigma * sqrt_t;
    const double disc = exp(-r * T);
    if (type == QC_OPT_CALL) {
        *out = S * norm_cdf(d1) - K * disc * norm_cdf(d2);
    } else {
        *out = K * disc * norm_cdf(-d2) - S * norm_cdf(-d1);
    }
    return 0;
}

int qc_bs_greeks(double S, double K, double T, double r, double sigma, qc_option_type_t type,
                 qc_theta_convention_t theta_convention, qc_bs_greeks_t *out) {
    if (out == NULL) return -1;
    if (type != QC_OPT_CALL && type != QC_OPT_PUT) return -1;
    if (theta_convention != QC_THETA_CALENDAR && theta_convention != QC_THETA_TRADING) return -1;
    if (validate_and_clamp(S, K, T, sigma, &T) != 0) return -1;

    if (T < 1e-7) {
        double delta = 0.0;
        if (type == QC_OPT_CALL) delta = S > K ? 1.0 : 0.0;
        else delta = S < K ? -1.0 : 0.0;
        *out = (qc_bs_greeks_t){delta, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0};
        return 0;
    }

    const double sqrt_t = sqrt(T);
    const double d1 = (log(S / K) + (r + 0.5 * sigma * sigma) * T) / (sigma * sqrt_t);
    const double d2 = d1 - sigma * sqrt_t;
    const double pdf_d1 = norm_pdf(d1);
    const double disc = exp(-r * T);

    const double delta = type == QC_OPT_CALL ? norm_cdf(d1) : norm_cdf(d1) - 1.0;
    const double gamma = pdf_d1 / (S * sigma * sqrt_t);
    const double vega_raw = S * pdf_d1 * sqrt_t;
    const double vega_1pct = vega_raw / 100.0;

    double theta_raw = -(S * pdf_d1 * sigma) / (2.0 * sqrt_t);
    double rho_raw;
    if (type == QC_OPT_CALL) {
        theta_raw -= r * K * disc * norm_cdf(d2);
        rho_raw = K * T * disc * norm_cdf(d2);
    } else {
        theta_raw += r * K * disc * norm_cdf(-d2);
        rho_raw = -K * T * disc * norm_cdf(-d2);
    }
    const double theta_calendar = theta_raw / 365.0;
    const double theta_trading = theta_raw / 252.0;

    out->delta = delta;
    out->gamma = gamma;
    out->vega = vega_raw;
    out->vega_1pct = vega_1pct;
    out->theta = theta_convention == QC_THETA_TRADING ? theta_trading : theta_calendar;
    out->theta_calendar = theta_calendar;
    out->theta_trading = theta_trading;
    out->rho = rho_raw;
    out->rho_1pct = rho_raw / 100.0;
    return 0;
}
