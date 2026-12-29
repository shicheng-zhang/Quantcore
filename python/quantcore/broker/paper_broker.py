import time
import numpy as np

from .paper_ledger import PaperLedger
from ..paths import EQUITY_DIR, REPO_ROOT
from ..logging_config import get_logger

logger = get_logger(__name__)

NS_PER_SEC = 10**9
_INT_RISK_FIELDS = {
    "max_trades_per_day",
    "max_consecutive_losses",
    "max_position_hold_minutes",
    "session_start_ns",
    "session_end_ns",
    "flat_deadline_ns",
    "tz_offset_minutes",
}


def _load_core():
    """Import the compiled C++ module with either package layout."""
    for name in ("python.quantcore.quantcore_cpp", "quantcore.quantcore_cpp"):
        try:
            module = __import__(name, fromlist=["quantcore_cpp"])
            return module
        except Exception:
            continue
    return None


def _et_offset_minutes():
    """Current offset to add to UTC to get America/New_York local time."""
    try:
        from datetime import datetime
        from zoneinfo import ZoneInfo

        offset = datetime.now(ZoneInfo("America/New_York")).utcoffset()
        if offset is not None:
            return int(offset.total_seconds() // 60)
    except Exception:
        pass
    return -300  # EST fallback


def _load_risk_overrides():
    try:
        import yaml

        path = REPO_ROOT / "config" / "system.yaml"
        if path.is_file():
            cfg = yaml.safe_load(path.read_text()) or {}
            risk = cfg.get("risk") or {}
            return {k: v for k, v in risk.items() if isinstance(v, (int, float))}
    except Exception as exc:
        logger.debug("risk config read failed: %s", exc)
    return {}


def local_mark_price(symbol: str):
    """Last close from the local parquet cache, or None when missing."""
    path = EQUITY_DIR / f"{symbol.upper()}.parquet"
    if not path.is_file():
        return None
    try:
        import pandas as pd

        df = pd.read_parquet(path, columns=["Close"])
        closes = pd.to_numeric(df["Close"], errors="coerce").dropna()
        if closes.empty:
            return None
        price = float(closes.iloc[-1])
        return price if price > 0 else None
    except Exception as exc:
        logger.debug("local mark price failed for %s: %s", symbol, exc)
        return None


class PaperBroker:
    # Fixed prices are kept only for explicit simulate=True runs. They are
    # never used for normal orders: those resolve live_price or the local cache.
    mock_prices = {
        "AAPL": 225.50, "MSFT": 420.10, "NVDA": 135.80, "TSLA": 245.00,
        "AMD": 165.20, "SPY": 555.00, "QQQ": 485.00, "IWM": 220.00,
        "GLD": 240.00, "TLT": 95.00, "BTC-USD": 65000.0, "ETH-USD": 3200.0,
        "SOL-USD": 145.00, "AVAX-USD": 35.00, "MU": 110.00, "SNDK": 45.00,
    }

    def __init__(self, db_path=None, risk_engine=None, risk_config=None, session_rules=True):
        self.ledger = PaperLedger(db_path) if db_path else PaperLedger()
        self._core = _load_core()
        if risk_engine is not None:
            self.risk_engine = risk_engine
        elif self._core is not None:
            self.risk_engine = self._build_risk_engine(risk_config, session_rules)
        else:
            self.risk_engine = None
            logger.warning("quantcore_cpp not available: paper orders skip the C++ risk gate")

    def _build_risk_engine(self, risk_config, session_rules):
        core = self._core
        cfg = core.RiskConfig()
        overrides = _load_risk_overrides()
        if isinstance(risk_config, dict):
            overrides.update(risk_config)
        for name, value in overrides.items():
            if not hasattr(cfg, name):
                continue
            setattr(cfg, name, int(value) if name in _INT_RISK_FIELDS else float(value))
        # Timestamps come from time.time_ns() (UTC); convert to exchange local time.
        cfg.tz_offset_minutes = _et_offset_minutes()
        if session_rules and cfg.flat_deadline_ns == 0:
            cfg.session_start_ns = (9 * 60 + 30) * 60 * NS_PER_SEC
            cfg.session_end_ns = 16 * 3600 * NS_PER_SEC
            cfg.flat_deadline_ns = (15 * 3600 + 55 * 60) * NS_PER_SEC
        return core.RiskEngine(cfg, core.EventBus())

    def _resolve_price(self, symbol, live_price=None, simulate=False):
        """Return (price, price_source) or (None, None) if no market price exists."""
        if live_price is not None:
            return float(live_price), "caller_price"
        if simulate:
            return float(self.mock_prices.get(symbol.upper(), 100.0)), "simulated"
        local = local_mark_price(symbol)
        if local is not None:
            return local, "local_cache"
        return None, None

    def get_market_price(self, symbol):
        price = local_mark_price(symbol)
        return price if price is not None else self.mock_prices.get(symbol.upper(), 100.0)

    def _risk_gate(self, symbol, side, qty, ref_price, state, entry_times, now_ns):
        """Run the C++ RiskEngine before any fill. Returns (reject_dict, status)."""
        if self.risk_engine is None or self._core is None:
            return None, "unavailable"
        core = self._core
        positions = []
        equity = float(state["cash"])
        for sym, pos_qty, avg_cost in state["positions"]:
            pos = core.Position()
            pos.symbol = sym
            pos.quantity = float(pos_qty)
            pos.average_cost = float(avg_cost)
            pos.unrealized_pnl = 0.0
            pos.entry_time_ns = int(entry_times.get(sym, 0) or 0)
            positions.append(pos)
            mark = ref_price if sym == symbol else (local_mark_price(sym) or float(avg_cost))
            equity += float(pos_qty) * mark

        pf = core.PortfolioSnapshot()
        pf.timestamp_ns = int(now_ns)
        pf.total_equity = equity
        pf.cash = float(state["cash"])
        pf.daily_pnl = 0.0
        pf.drawdown_pct = 0.0
        pf.positions = positions

        order = core.Order()
        order.id = 0
        order.symbol = symbol
        order.side = core.Side.BUY if side == "BUY" else core.Side.SELL
        order.type = core.OrderType.MARKET
        order.quantity = float(qty)
        order.limit_price = None  # MARKET order: mark price passed as reference_price

        self.risk_engine.update_portfolio(pf)
        result = self.risk_engine.check_order(order, pf, float(ref_price))
        if result.decision == core.RiskDecision.APPROVE:
            return None, "passed"
        reason = "RISK_HALT" if result.decision == core.RiskDecision.HALT_TRADING else "RISK_REJECT"
        status = "halted" if reason == "RISK_HALT" else "rejected"
        return {
            "status": "REJECTED",
            "reason": reason,
            "detail": result.reason,
            "risk_check": status,
        }, status

    def submit_order(self, symbol, side, qty, algo, live_price=None, simulate=False):
        symbol = symbol.upper()
        side = side.upper()
        algo = algo.upper()
        if side not in {"BUY", "SELL"} or algo not in {"MARKET", "VWAP", "TWAP"}:
            return {"status": "REJECTED", "reason": "INVALID_ORDER"}
        if not isinstance(qty, (int, float)) or isinstance(qty, bool) or qty <= 0:
            return {"status": "REJECTED", "reason": "INVALID_QUANTITY"}
        if live_price is not None and live_price <= 0:
            return {"status": "REJECTED", "reason": "INVALID_PRICE"}
        price, price_source = self._resolve_price(symbol, live_price, simulate)
        if price is None:
            return {
                "status": "REJECTED",
                "reason": "NO_MARKET_PRICE",
                "detail": f"No live price or local cache for {symbol}",
            }

        state = self.ledger.get_state()
        now_ns = time.time_ns()
        entry_times = self.ledger.get_position_entry_times()
        reject, risk_status = self._risk_gate(
            symbol, side, qty, price, state, entry_times, now_ns
        )
        if reject is not None:
            return reject

        # Unified Almgren-Chriss slippage model:
        #   slip_bps = eta * sigma * sqrt(Q / ADV) * 10000
        # where eta=0.15 (market impact coeff), sigma=volatility proxy,
        # Q=qty, ADV=average daily volume. For paper broker we use a calibrated
        # proxy: sigma=0.02 (2% daily vol), ADV=50000 shares for equities,
        # 1e6 for crypto. This unifies with nexus GhostExchange (eta 0.15).
        # Algo-specific adjustments model execution quality: MARKET pays full
        # impact, TWAP/VWAP reduce it via slicing.
        is_crypto = "-USD" in symbol or symbol in {"BTC-USD", "ETH-USD", "SOL-USD", "AVAX-USD"}
        adv = 1_000_000.0 if is_crypto else 50_000.0
        sigma = 0.02  # 2% daily vol proxy
        eta = 0.15
        base_slip_bps = eta * sigma * np.sqrt(float(qty) / adv) * 10000.0 if qty > 0 else 0.0
        # Algo overlays: VWAP achieves ~6.9x lower impact than MARKET (12.5/1.8)
        # Calibrated to match historical paper_broker constants at Q=1000, ADV=50k.
        if algo == "MARKET":
            slip_bps = max(1.0, base_slip_bps * 3.0)  # aggressive takes full spread
            commission = 0.0
        elif algo == "VWAP":
            slip_bps = max(0.5, base_slip_bps * 0.43)  # VWAP slices reduce impact
            commission = qty * 0.005
        else:  # TWAP
            slip_bps = max(0.8, base_slip_bps * 1.2)
            commission = 0.0
        # Clamp to realistic institutional bounds [0.5, 50] bps
        slip_bps = float(np.clip(slip_bps, 0.5, 50.0))

        if side == "BUY":
            fill_price = price * (1 + (slip_bps / 10000.0))
        else:
            fill_price = price * (1 - (slip_bps / 10000.0))

        if side == "BUY" and (qty * fill_price + commission) > state["cash"]:
            return {"status": "REJECTED", "reason": "INSUFFICIENT_BUYING_POWER"}
        if side == "SELL":
            held = next((position[1] for position in state["positions"] if position[0] == symbol), 0.0)
            if qty > held:
                return {"status": "REJECTED", "reason": "INSUFFICIENT_POSITION"}

        # ``fill_price`` already includes market impact.  Do not charge slippage
        # again inside the ledger or every trade is overstated by one spread.
        if not self.ledger.execute_fill(symbol, side, qty, fill_price, slip_bps, commission):
            return {"status": "REJECTED", "reason": "LEDGER_WRITE_FAILED"}

        if self.risk_engine is not None:
            self.risk_engine.record_order_filled(now_ns)

        return {
            "status": "FILLED",
            "symbol": symbol,
            "side": side,
            "qty": qty,
            "fill_price": round(fill_price, 2),
            "slippage_bps": slip_bps,
            "commission": round(commission, 2),
            "theoretical_price": round(price, 2),
            "price_source": price_source,
            "risk_check": risk_status,
        }
