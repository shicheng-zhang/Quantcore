/* Black-Scholes pricing and Greeks (port of python/quantcore/vol/black_scholes.py). */
#ifndef QUANTCORE_BLACK_SCHOLES_H
#define QUANTCORE_BLACK_SCHOLES_H

typedef enum {
    QC_OPT_CALL = 0,
    QC_OPT_PUT = 1
} qc_option_type_t;

typedef enum {
    QC_THETA_CALENDAR = 0,
    QC_THETA_TRADING = 1
} qc_theta_convention_t;

typedef struct {
    double delta;
    double gamma;
    double vega;         /* per 1.00 (100 points) of vol */
    double vega_1pct;    /* vega / 100 */
    double theta;        /* according to theta_convention */
    double theta_calendar;
    double theta_trading;
    double rho;          /* per 1.00 (100 points) of rate */
    double rho_1pct;     /* rho / 100 */
} qc_bs_greeks_t;

/* Return 0 on success, -1 for invalid inputs (S <= 0, K <= 0, sigma <= 0,
 * bad option type, NULL out). T <= 0 is clamped to one minute in years, as
 * in the Python version. */
int qc_bs_price(double S, double K, double T, double r, double sigma, qc_option_type_t type,
                double *out);
int qc_bs_greeks(double S, double K, double T, double r, double sigma, qc_option_type_t type,
                 qc_theta_convention_t theta_convention, qc_bs_greeks_t *out);

#endif /* QUANTCORE_BLACK_SCHOLES_H */
