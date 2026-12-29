"""Broker endpoints: paper trading, Alpaca integration, autopilot control."""
import asyncio
from fastapi import APIRouter, Depends, HTTPException
from .. import state
from ..runtime import degraded
from ..schemas import PaperOrder, AlpacaCreds
from ..security import require_control_access

try:
    from python.quantcore.paths import DATA_DIR
except ImportError:  # pragma: no cover - when python/ is already on sys.path
    from quantcore.paths import DATA_DIR

router = APIRouter(tags=["broker"])

_EMPTY_PAPER_STATE = {"cash": 0, "initial_cash": 0, "positions": []}
AUTOPILOT_FLAG = DATA_DIR / "autopilot.flag"


@router.get("/api/paper/state")
async def get_paper_state():
    if state.paper_broker is None:
        return degraded("Paper broker", state=dict(_EMPTY_PAPER_STATE), trades=[])
    try:
        s = await asyncio.to_thread(state.paper_broker.ledger.get_state)
        trades = await asyncio.to_thread(state.paper_broker.ledger.get_recent_trades)
        return {"state": s, "trades": trades}
    except Exception as e:
        return degraded("Paper broker", str(e), state=dict(_EMPTY_PAPER_STATE), trades=[])


@router.post("/api/paper/order")
async def submit_paper_order(order: PaperOrder, _: None = Depends(require_control_access)):
    if state.paper_broker is None:
        return degraded("Paper broker", status="REJECTED", reason="Broker unavailable")
    try:
        mark = await asyncio.to_thread(state.get_mark_price, order.symbol)
        result = await asyncio.to_thread(
            state.paper_broker.submit_order, order.symbol, order.side, order.qty, order.algo, mark
        )
        if result.get("status") == "FILLED":
            asyncio.create_task(state.broadcast_tape(result))
        return result
    except Exception as e:
        return degraded("Paper broker", str(e), status="REJECTED", reason=str(e))


@router.post("/api/paper/reset")
async def reset_paper_account(_: None = Depends(require_control_access)):
    if state.paper_broker is None:
        return degraded("Paper broker", status="ERROR")
    await asyncio.to_thread(state.paper_broker.ledger.reset_account)
    return {"status": "RESET"}


@router.post("/api/paper/autopilot/engage")
async def engage_autopilot(_: None = Depends(require_control_access)):
    AUTOPILOT_FLAG.parent.mkdir(parents=True, exist_ok=True)
    AUTOPILOT_FLAG.write_text("ACTIVE")
    return {"status": "ENGAGED"}


@router.post("/api/paper/autopilot/disengage")
async def disengage_autopilot(_: None = Depends(require_control_access)):
    if AUTOPILOT_FLAG.exists():
        AUTOPILOT_FLAG.unlink()
    return {"status": "DISENGAGED"}


@router.get("/api/paper/autopilot/status")
async def autopilot_status():
    return {"active": AUTOPILOT_FLAG.exists()}


# --- Alpaca (single definition — duplicate removed per release checklist #12) ---
@router.post("/api/alpaca/config")
async def config_alpaca(creds: AlpacaCreds, _: None = Depends(require_control_access)):
    if state.alpaca_broker is None:
        return degraded("Alpaca broker", status="ERROR")
    try:
        state.alpaca_broker.save_creds(creds.key_id, creds.secret_key, creds.base_url)
    except ValueError as e:
        raise HTTPException(status_code=400, detail=str(e))
    return {"status": "SAVED"}


@router.get("/api/alpaca/status")
async def alpaca_status():
    if state.alpaca_broker is None:
        return degraded("Alpaca broker", configured=False)
    if not state.alpaca_broker.is_configured():
        return {"configured": False}
    try:
        acc = await asyncio.to_thread(state.alpaca_broker.get_account)
    except Exception as e:
        return degraded("Alpaca broker", str(e), configured=True)
    if acc:
        return {"configured": True, "equity": acc.get("equity"), "buying_power": acc.get("buying_power")}
    return degraded("Alpaca broker", "Failed to fetch account", configured=True)


@router.post("/api/alpaca/order")
async def submit_alpaca_order(order: PaperOrder, _: None = Depends(require_control_access)):
    if state.alpaca_broker is None:
        return degraded("Alpaca broker", status="REJECTED", reason="Alpaca broker unavailable")
    try:
        return await asyncio.to_thread(
            state.alpaca_broker.submit_order, order.symbol, order.side, order.qty, order.algo
        )
    except Exception as e:
        return degraded("Alpaca broker", str(e), status="REJECTED", reason=str(e))
