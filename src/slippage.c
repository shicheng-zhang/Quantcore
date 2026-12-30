#include "quantcore/slippage.h"

#include <math.h>
#include <string.h>

void qc_slippage_default_model(qc_slippage_model_t *model, int is_crypto) {
    if (model == NULL) return;
    model->eta = 0.15;
    model->sigma = 0.02;
    model->is_crypto = is_crypto ? 1 : 0;
    model->adv = is_crypto ? 1000000.0 : 50000.0;
}

double qc_slippage_base_bps(double qty, double sigma, double adv, double eta) {
    if (qty <= 0.0 || adv <= 0.0 || sigma <= 0.0) return 0.0;
    return eta * sigma * sqrt(qty / adv) * 10000.0;
}

double qc_slippage_algo_bps(const char *algo, double qty, const qc_slippage_model_t *model) {
    if (model == NULL) return 0.0;
    double base = qc_slippage_base_bps(qty, model->sigma, model->adv, model->eta);
    double slip;
    if (algo != NULL && strcmp(algo, "MARKET") == 0) {
        slip = fmax(1.0, base * 3.0);
    } else if (algo != NULL && strcmp(algo, "VWAP") == 0) {
        slip = fmax(0.5, base * 0.43);
    } else {
        slip = fmax(0.8, base * 1.2);
    }
    if (slip < 0.5) slip = 0.5;
    if (slip > 50.0) slip = 50.0;
    return slip;
}

double qc_slippage_commission(const char *algo, double qty) {
    if (algo != NULL && strcmp(algo, "VWAP") == 0 && qty > 0.0) return qty * 0.005;
    return 0.0;
}

double qc_slippage_fill_price(double price, int is_buy, double slip_bps) {
    if (is_buy) return price * (1.0 + slip_bps / 10000.0);
    return price * (1.0 - slip_bps / 10000.0);
}
