"""Analytics endpoints: overview, symbols, trend, predictions, signals, performance."""
import asyncio
import re
from fastapi import APIRouter, Depends, HTTPException, Path, Query
from .. import state
from ..runtime import degraded, degraded_list
from ..schemas import Interval, Period, SymbolRequest, SYMBOL_PATH_PATTERN
from ..security import require_control_access

router = APIRouter(tags=["analytics"])


def _unavailable() -> bool:
    return state.analytics is None or getattr(state, "analytics_degraded", False)


@router.get("/api/overview")
async def get_overview():
    if _unavailable():
        return degraded("Analytics", total_symbols=0, latest_prices={}, system_status="Degraded")
    try:
        return await asyncio.to_thread(state.analytics.get_overview)
    except Exception as e:
        return degraded(
            "Analytics", str(e), total_symbols=0, latest_prices={}, system_status="Degraded"
        )


@router.get("/api/symbols")
async def get_symbols():
    if _unavailable():
        return degraded_list()
    try:
        return await asyncio.to_thread(state.analytics.get_symbols)
    except Exception:
        return degraded_list()


@router.get("/api/trend/{symbol}")
async def get_trend(
    symbol: str = Path(pattern=SYMBOL_PATH_PATTERN),
    period: Period = "1y",
    interval: Interval = "1d",
):
    if _unavailable():
        return degraded("Analytics", symbol=symbol)
    try:
        return await asyncio.to_thread(state.analytics.get_trend_analysis, symbol, period, interval)
    except Exception as e:
        return degraded("Analytics", str(e), symbol=symbol)


# NOTE: /api/predictions/screener must be declared before /api/predictions/{symbol},
# otherwise the path parameter route matches "screener" first.
@router.get("/api/predictions/screener")
async def get_prediction_screener(
    interval: Interval = "1d",
    period: Period = "1y",
):
    if _unavailable():
        return degraded_list()
    try:
        return await asyncio.to_thread(state.analytics.get_prediction_screener, interval, period)
    except Exception:
        return degraded_list()


@router.get("/api/predictions/{symbol}")
async def get_predictions(
    symbol: str = Path(pattern=SYMBOL_PATH_PATTERN),
    period: Period = "1y",
    interval: Interval = "1d",
):
    if _unavailable():
        return degraded("Analytics", symbol=symbol)
    try:
        return await asyncio.to_thread(state.analytics.get_predictions, symbol, period, interval)
    except Exception as e:
        return degraded("Analytics", str(e), symbol=symbol)


@router.get("/api/predictions/advanced/{symbol}")
async def get_advanced_predictions(
    symbol: str = Path(pattern=SYMBOL_PATH_PATTERN),
    period: Period = "1y",
    interval: Interval = "1d",
    horizon: int = Query(default=10, ge=1, le=200),
):
    if _unavailable():
        return degraded("Analytics", symbol=symbol)
    try:
        return await asyncio.to_thread(
            state.analytics.get_advanced_predictions, symbol, period, interval, horizon
        )
    except Exception as e:
        return degraded("Analytics", str(e), symbol=symbol)


@router.get("/api/predictions/review/{symbol}")
async def get_prediction_review(
    symbol: str = Path(pattern=SYMBOL_PATH_PATTERN),
    period: Period = "1y",
    interval: Interval = "1d",
    bars: int = Query(default=40, ge=1, le=500),
):
    if _unavailable():
        return degraded("Analytics", symbol=symbol)
    try:
        return await asyncio.to_thread(
            state.analytics.get_prediction_review, symbol, period, interval, bars
        )
    except Exception as e:
        return degraded("Analytics", str(e), symbol=symbol)


@router.get("/api/signals")
async def get_signals():
    if _unavailable():
        return degraded_list()
    try:
        return await asyncio.to_thread(state.analytics.get_recent_signals)
    except Exception:
        return degraded_list()


def _paper_performance() -> dict:
    """Measured paper-ledger metrics only. No market-data row counts."""
    ledger = state.paper_broker.ledger
    account = ledger.get_state()
    trades = ledger.get_recent_trades(100000)
    cash = float(account.get("cash", 0.0))
    initial = float(account.get("initial_cash", 0.0))
    positions = account.get("positions", [])
    cost_basis = sum(float(qty) * float(avg_cost) for _, qty, avg_cost in positions)
    slips = [float(t[5]) for t in trades if len(t) > 5 and t[5] is not None]
    return {
        "trades_executed": len(trades),
        "open_positions": len(positions),
        "net_pnl": round(cash + cost_basis - initial, 2),
        "avg_slippage_bps": round(sum(slips) / len(slips), 2) if slips else None,
        "message": "Measured from the paper ledger. Win rate and Sharpe are not computed from ledger fills.",
    }


@router.get("/api/performance")
async def get_performance():
    if state.paper_broker is None:
        return degraded(
            "Performance", trades_executed=None, open_positions=None,
            net_pnl=None, avg_slippage_bps=None,
            message="Paper ledger unavailable.",
        )
    try:
        return await asyncio.to_thread(_paper_performance)
    except Exception as e:
        return degraded(
            "Performance", str(e), trades_executed=None, open_positions=None,
            net_pnl=None, avg_slippage_bps=None,
            message="Paper ledger read failed.",
        )


@router.post("/api/symbols")
async def add_symbol(req: SymbolRequest, _: None = Depends(require_control_access)):
    if _unavailable():
        return degraded("Analytics")
    try:
        await asyncio.to_thread(state.analytics.add_symbol, req.symbol)
        return {"status": "success", "symbol": req.symbol.upper()}
    except Exception as e:
        raise HTTPException(status_code=400, detail=str(e))


@router.delete("/api/symbols/{symbol}")
async def remove_symbol(symbol: str, _: None = Depends(require_control_access)):
    if _unavailable():
        return degraded("Analytics")
    try:
        if not re.fullmatch(r"[A-Za-z0-9._-]{1,16}", symbol):
            raise ValueError("Invalid symbol")
        await asyncio.to_thread(state.analytics.remove_symbol, symbol)
        return {"status": "success"}
    except Exception as e:
        raise HTTPException(status_code=404, detail=str(e))
