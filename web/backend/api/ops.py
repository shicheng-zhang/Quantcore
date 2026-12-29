"""Ops endpoints: CIO War Room, kill switch, surveillance, Level 4 Sim ledger."""
import asyncio
import json
import os
import struct
import subprocess
import sys
from datetime import datetime, timezone
from fastapi import APIRouter, Depends
from fastapi.responses import JSONResponse
from .. import state
from ..security import require_control_access

try:
    from python.quantcore.cio.veto_counter import read_veto_count
    from python.quantcore.paths import DATA_DIR
except ImportError:  # pragma: no cover - when python/ is already on sys.path
    from quantcore.cio.veto_counter import read_veto_count
    from quantcore.paths import DATA_DIR

router = APIRouter(tags=["ops"])

BASE_DIR = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..', '..'))
SURVEILLANCE_HALT_FLAG = DATA_DIR / "surveillance_halt.flag"
LEDGER_PATH = DATA_DIR / "audit_ledger.bin"


UNAVAILABLE_CIO_FIELDS = ["capital_protected", "execution_alpha_bps", "sharpe_30d"]
CIO_NOTES = (
    "capital_protected, execution_alpha_bps and sharpe_30d are not measured "
    "from the current ledger data and are returned as null"
)


def _empty_cio_metrics(error: str | None = None) -> dict:
    payload = {
        "total_pnl": 0.0,
        "avg_slippage_bps": None,
        "vetoes_triggered": 0,
        "capital_protected": None,
        "execution_alpha_bps": None,
        "sharpe_30d": None,
        "trades_executed": 0,
        "unavailable": list(UNAVAILABLE_CIO_FIELDS),
        "notes": CIO_NOTES,
    }
    if error:
        payload["error"] = error
    return payload


@router.get("/api/cio/metrics")
async def get_cio_metrics():
    """Report only what the paper ledger can actually measure.

    Realized P&L = cash + open positions at cost basis - initial cash.
    Average slippage comes from the recorded fills. The veto count comes from
    the durable counter written by the quant daemon. Anything that would need
    a counterfactual or trade-level P&L history is returned as null.
    """
    try:
        vetoes = await asyncio.to_thread(read_veto_count)
        if state.paper_broker is None:
            payload = _empty_cio_metrics("Broker unavailable")
            payload["vetoes_triggered"] = vetoes
            return JSONResponse(status_code=503, content=payload)
        ledger_state = await asyncio.to_thread(state.paper_broker.ledger.get_state)
        trades = await asyncio.to_thread(state.paper_broker.ledger.get_recent_trades, 1000)
        cash = float(ledger_state["cash"])
        initial = float(ledger_state["initial_cash"])
        cost_basis = sum(float(qty) * float(avg_cost) for _, qty, avg_cost in ledger_state["positions"])
        realized_pnl = cash + cost_basis - initial
        # trades row: (ts, symbol, side, qty, price, slippage_bps, commission)
        slips = [float(t[5]) for t in trades if len(t) > 5 and t[5] is not None]
        avg_slip = round(sum(slips) / len(slips), 2) if slips else None
        return {
            "total_pnl": round(realized_pnl, 2),
            "avg_slippage_bps": avg_slip,
            "vetoes_triggered": vetoes,
            "capital_protected": None,
            "execution_alpha_bps": None,
            "sharpe_30d": None,
            "trades_executed": len(trades),
            "unavailable": list(UNAVAILABLE_CIO_FIELDS),
            "notes": CIO_NOTES,
        }
    except Exception as e:
        return JSONResponse(status_code=503, content=_empty_cio_metrics(str(e)))


@router.post("/api/ops/kill_switch")
async def trigger_kill(_: None = Depends(require_control_access)):
    SURVEILLANCE_HALT_FLAG.parent.mkdir(parents=True, exist_ok=True)
    SURVEILLANCE_HALT_FLAG.write_text("MANUAL_KILL_SWITCH")
    return {"status": "HALTED"}


@router.post("/api/ops/reset")
async def reset_ops(_: None = Depends(require_control_access)):
    if SURVEILLANCE_HALT_FLAG.exists():
        SURVEILLANCE_HALT_FLAG.unlink()
    return {"status": "RESET"}


@router.post("/api/ops/start_surveillance")
async def start_surveillance(_: None = Depends(require_control_access)):
    result = await asyncio.to_thread(subprocess.run, [sys.executable, "python/scripts/supervisor.py", "start", "surveillance"], cwd=BASE_DIR, capture_output=True, text=True, timeout=10)
    return {"status": "STARTED" if not result.returncode else "ERROR", "message": result.stderr or result.stdout}


@router.get("/api/sim/ledger_verify")
async def verify_ledger():
    """Walk the Nexus FNV-1a hash chain and report what it actually contains.

    Previous implementation returned `size > 0` and printed "Chain verified.",
    which is not a verification. This parses every LogEntry
    (seq, ts, prev_hash, curr_hash — 32 bytes each, written by
    nexus/include/audit_ledger.h) and checks the two properties the chain can
    actually provide: prev_hash linkage and monotonic sequence numbers.
    """
    if not LEDGER_PATH.exists():
        return {"valid": False, "msg": "No ledger found", "entries": 0}

    result = await asyncio.to_thread(_verify_ledger_file, str(LEDGER_PATH))
    return result


LEDGER_SEED = 0x123456789ABCDEF  # nexus MerkleLedger initial chain seed
LEDGER_ROTATION_MARKER = 0x524F544154494F4E  # "ROTATION" marker written after a planned 50 MB rotation
LEDGER_ENTRY_FMT = "<4Q"         # seq, ts, prev_hash, curr_hash
LEDGER_ENTRY_SIZE = struct.calcsize(LEDGER_ENTRY_FMT)


def _diagnose(entries: int, chain_breaks: int, restarts: int, anomalies: int,
              rotations: int = 0) -> str:
    """Explain *why* a chain failed, so the operator can act on it.

    A single nexus process serialises appends with an in-process mutex, so its
    own writes stay perfectly linear. Breaks therefore mean more than one
    writer touched the file: two processes each carry an independent
    seq_counter_ and chain head, so they interleave. Fixing that needs a
    cross-process lock (flock) or a single writer, which is an engine fix, not
    a verifier fix.
    """
    if entries == 0:
        return "empty ledger"
    if chain_breaks > 0:
        return (
            f"{chain_breaks} chain break(s): more than one writer process appended to this file. "
            "MerkleLedger's mutex is process-local, so concurrent nexus processes interleave "
            "independent chains. Needs flock() or a single writer in the engine."
        )
    if restarts or rotations:
        return (f"{restarts} clean process restart(s) and {rotations} planned rotation(s); "
                "chain re-rooted as designed.")
    return "chain intact"


def _verify_ledger_file(path: str) -> dict:
    """Parse and verify the binary hash chain. Never raises — reports instead."""
    try:
        with open(path, "rb") as f:
            raw = f.read()
    except OSError as e:
        return {"valid": False, "msg": f"ledger unreadable: {e}", "entries": 0}

    entries = 0
    restarts = 0
    rotations = 0
    chain_breaks = 0
    anomalies = []
    last_seq = None
    first_seq = None
    prev_seq = None
    head = LEDGER_SEED
    first_ts = None
    last_ts = None

    body = len(raw) - (len(raw) % LEDGER_ENTRY_SIZE)
    trailing = len(raw) - body

    for offset in range(0, body, LEDGER_ENTRY_SIZE):
        seq, ts, prev_hash, curr_hash = struct.unpack_from(LEDGER_ENTRY_FMT, raw, offset)

        if prev_hash != head:
            if prev_hash == LEDGER_ROTATION_MARKER:
                # Planned rotation: the new file starts from the rotation marker.
                rotations += 1
                head = LEDGER_ROTATION_MARKER
            elif prev_hash == LEDGER_SEED and offset > 0:
                # A nexus restart re-seeds current_hash_ but keeps appending to
                # the same file, so the chain legitimately re-roots. Count it
                # rather than reporting corruption.
                restarts += 1
                head = LEDGER_SEED
            else:
                # A foreign prev_hash means another writer process was here.
                chain_breaks += 1
                anomalies.append(f"prev_hash break at entry {seq} (offset {offset})")
                head = prev_hash  # resync so the rest of the file is still checked

        if prev_seq is not None and seq == prev_seq + 1:
            pass
        elif prev_seq is not None and restarts and seq == 0:
            pass  # sequence counter reset by the restart above
        elif prev_seq is not None and rotations and seq == 1:
            pass  # sequence counter reset by the planned rotation above
        elif prev_seq is not None:
            anomalies.append(f"sequence gap: {prev_seq} -> {seq}")

        if first_seq is None:
            first_seq = seq
        if first_ts is None:
            first_ts = ts
        last_ts = ts
        prev_seq = seq
        last_seq = seq
        head = curr_hash
        entries += 1

    if trailing:
        anomalies.append(f"{trailing} trailing bytes — interrupted write, file is truncated")

    span_s = None
    if first_ts is not None and last_ts is not None and last_ts >= first_ts:
        span_s = round((last_ts - first_ts) / 1e9, 1)

    return {
        "valid": entries > 0 and not anomalies,
        "msg": "Chain verified." if entries > 0 and not anomalies else "Chain has anomalies.",
        "entries": entries,
        "first_seq": first_seq,
        "last_seq": last_seq,
        "head": f"{head:016x}" if entries else None,
        "seed": f"{LEDGER_SEED:016x}",
        "restarts": restarts,
        "rotations": rotations,
        "chain_breaks": chain_breaks,
        "diagnosis": _diagnose(entries, chain_breaks, restarts, len(anomalies), rotations),
        "anomalies": anomalies[:20],
        "anomaly_count": len(anomalies),
        "size_bytes": len(raw),
        "monotonic_span_s": span_s,
        "algorithm": "sha256-64 (truncated SHA-256 chain; order verification, not full 256-bit tamper evidence)",
        "checked_at": datetime.now(timezone.utc).isoformat(),
    }
