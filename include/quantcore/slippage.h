/* Unified Almgren-Chriss slippage model.
 *
 * One set of coefficients is shared by the paper broker, the execution
 * algorithms and the engine: eta = 0.15, sigma proxy 0.02 daily, ADV 50,000
 * for equities and 1,000,000 for crypto. Algo overlays model execution
 * quality: MARKET pays full impact, TWAP and VWAP reduce it by slicing.
 */
#ifndef QUANTCORE_SLIPPAGE_H
#define QUANTCORE_SLIPPAGE_H

typedef struct {
    double eta;
    double sigma;
    double adv;
    int is_crypto;
} qc_slippage_model_t;

void qc_slippage_default_model(qc_slippage_model_t *model, int is_crypto);

/* Almgren-Chriss base impact in bps: eta * sigma * sqrt(qty / adv) * 10000. */
double qc_slippage_base_bps(double qty, double sigma, double adv, double eta);

/* Algo-specific slippage in bps, clamped to [0.5, 50]. */
double qc_slippage_algo_bps(const char *algo, double qty, const qc_slippage_model_t *model);

/* Commission: VWAP charges qty * 0.005, MARKET and TWAP charge 0. */
double qc_slippage_commission(const char *algo, double qty);

/* Fill price including slippage: BUY pays up, SELL receives less. */
double qc_slippage_fill_price(double price, int is_buy, double slip_bps);

#endif /* QUANTCORE_SLIPPAGE_H */
