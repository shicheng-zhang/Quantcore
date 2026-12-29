"""Time Machine stress tests.

Two modes:
1. Benchmark replay (default): replays real cached daily closes for the
   scenario benchmark. BTC-USD for the 2022 crypto winter, SPY for the 2020
   pandemic and for the baseline window. No random price paths.
2. Strategy-aware (Risk Gauntlet): applies a generated shock overlay to real
   strategy returns. The overlay is simulated and is labelled as synthetic.

There are no invented veto counts, slippage values, or "capital saved" figures.
"""
import json
import os
from pathlib import Path
from datetime import datetime

import numpy as np

from ..paths import DATA_DIR

DAYS = 500
INITIAL_EQUITY = 1_000_000.0

SCENARIOS = {
    "2022_crypto_winter": {
        "symbol": "BTC-USD",
        "end": "2022-12-31",
        "label": "2022 Crypto Winter (LUNA/FTX contagion)",
        "threshold": -50.0,
    },
    "2020_pandemic": {
        "symbol": "SPY",
        "end": "2020-06-30",
        "label": "2020 Pandemic Flash Crash",
        "threshold": -35.0,
    },
    "baseline": {
        "symbol": "SPY",
        "end": None,
        "label": "Baseline: latest 500 SPY trading sessions",
        "threshold": -30.0,
    },
}


class TimeMachine:
    def __init__(self):
        self.report_path = str(DATA_DIR / "time_machine_report.json")

    def _replay_benchmark(self, symbol: str, end):
        path = Path(DATA_DIR) / "raw" / "equities" / f"{symbol}.parquet"
        if not path.exists():
            raise FileNotFoundError(f"No cached market data file for {symbol}: {path.name}")
        import pandas as pd

        df = pd.read_parquet(path, columns=["Date", "Close"]).dropna(subset=["Close"])
        if df.empty:
            raise ValueError(f"Cached market data for {symbol} is empty")
        dt = pd.to_datetime(df["Date"], utc=True)
        df = df.assign(_dt=dt).sort_values("_dt")
        if end is not None:
            df = df[df["_dt"] <= pd.Timestamp(end, tz="UTC")]
        df = df.tail(DAYS + 1)
        if len(df) < 61:
            raise ValueError(f"Not enough cached {symbol} history for a stress replay")
        closes = df["Close"].astype(float).to_numpy()
        returns = np.diff(closes) / closes[:-1]
        dates = [d.strftime("%Y-%m-%d") for d in df["_dt"].iloc[1:]]
        return returns, dates, symbol

    def _strategy_returns_with_shock(self, scenario: str, strategy_returns, seed):
        rets = np.asarray(strategy_returns, dtype=float)
        rets = np.nan_to_num(rets, nan=0.0, posinf=0.05, neginf=-0.05)
        if len(rets) >= DAYS:
            returns = rets[-DAYS:].copy()
        else:
            returns = np.concatenate([np.zeros(DAYS - len(rets)), rets])

        # Fixed default seed per run so the same scenario gives the same result.
        rng = np.random.default_rng(seed if seed is not None else 20221231)
        if scenario == "2022_crypto_winter":
            returns[200:220] += rng.normal(-0.015, 0.020, 20)
        elif scenario == "2020_pandemic":
            returns[100:110] += rng.normal(-0.025, 0.025, 10)
            returns[110:130] += rng.normal(0.015, 0.015, 20)

        import pandas as pd

        end = SCENARIOS[scenario]["end"] or datetime.now().strftime("%Y-%m-%d")
        dates = [d.strftime("%Y-%m-%d") for d in pd.bdate_range(end=end, periods=len(returns))]
        return returns, dates

    def run_stress_test(self, scenario="2022_crypto_winter", seed=None, strategy_returns=None):
        if scenario not in SCENARIOS:
            raise ValueError(f"Unknown scenario: {scenario}")
        cfg = SCENARIOS[scenario]

        if strategy_returns is not None:
            returns, dates = self._strategy_returns_with_shock(scenario, strategy_returns, seed)
            is_synthetic = scenario != "baseline"
            data_source = "Strategy returns from backtest" + (
                " + generated scenario shock" if is_synthetic else ""
            )
            model_note = (
                "Real strategy returns are stressed with a generated shock overlay. "
                "The shock magnitudes are simulated, not historical."
                if is_synthetic
                else "Real strategy returns replayed with no added shock."
            )
        else:
            returns, dates, symbol = self._replay_benchmark(cfg["symbol"], cfg["end"])
            is_synthetic = False
            data_source = f"Cached {symbol} daily closes (Yahoo Finance local cache)"
            model_note = (
                "Historical replay of cached benchmark daily closes. This tests the "
                "benchmark path, not a strategy, because no strategy return series is stored."
            )

        equity = np.cumprod(1.0 + returns) * INITIAL_EQUITY
        running_max = np.maximum.accumulate(equity)
        drawdown = (equity - running_max) / running_max

        max_dd = float(np.min(drawdown))
        max_dd_idx = int(np.argmin(drawdown))
        peak_before = float(running_max[max_dd_idx])
        recovery_idx = None
        for i in range(max_dd_idx, len(equity)):
            if equity[i] >= peak_before:
                recovery_idx = i
                break
        recovery_days = int(recovery_idx - max_dd_idx) if recovery_idx is not None else None

        report = {
            "report_version": 2,
            "scenario": scenario,
            "crash_label": cfg["label"],
            "data_source": data_source,
            "is_synthetic": is_synthetic,
            "model_note": model_note,
            "threshold_note": (
                f"Risk Gauntlet reject threshold for this scenario: "
                f"{cfg['threshold']:.0f}% max drawdown."
            ),
            "dates": dates,
            "equity": [round(float(x), 2) for x in equity],
            "drawdown": [round(float(x * 100), 4) for x in drawdown],
            "max_dd_pct": round(max_dd * 100, 2),
            "max_dd_date": dates[max_dd_idx],
            "recovery_days": recovery_days,
            "final_equity": round(float(equity[-1]), 2),
        }

        os.makedirs(os.path.dirname(self.report_path) or ".", exist_ok=True)
        with open(self.report_path, "w", encoding="utf-8") as f:
            json.dump(report, f)
        return report
