"""Infrastructure endpoints: Hive-Mind IPC, StatArb, Time Machine, Macro Desk,
Satellite alt-data, Volatility Desk, Alpha Decay (MLOps), Risk Gauntlet, Seed Guard."""
import asyncio
import json
import os
import subprocess
import sys
import numpy as np
from fastapi import APIRouter, Depends, Query
from .. import state
from ..schemas import GauntletRequest
from ..security import require_control_access
from ..runtime import degraded, read_json
from python.quantcore.paths import DATA_DIR

router = APIRouter(tags=["infra"])

BASE_DIR = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..', '..'))


# --- HIVE-MIND IPC ---
@router.post("/api/hivemind/start_daemon")
async def start_daemon(_: None = Depends(require_control_access)):
    result = await asyncio.to_thread(subprocess.run, [sys.executable, "python/scripts/supervisor.py", "start", "hivemind"], cwd=BASE_DIR, capture_output=True, text=True, timeout=10)
    return {"status": "STARTED" if not result.returncode else "ERROR", "message": result.stderr or result.stdout}


@router.get("/api/hivemind/status")
async def hivemind_status():
    path = os.path.join(BASE_DIR, "data", "hivemind_ui.json")
    if not os.path.exists(path):
        return {"active": False}
    return read_json(path, {"active": False, "status": "DEGRADED"})


@router.get("/api/hivemind/logs")
async def hivemind_logs():
    path = os.path.join(BASE_DIR, "data", "runtime", "hivemind.log")
    if not os.path.exists(path):
        return {"logs": "Waiting for daemon..."}
    with open(path, "r") as f:
        lines = f.readlines()
    return {"logs": "".join(lines[-20:])}


# --- STATARB CRUCIBLE ---
@router.get("/api/statarb/status")
async def statarb_status():
    path = os.path.join(BASE_DIR, "data", "stat_arb_ui.json")
    if not os.path.exists(path):
        return {"active": False, "top_pairs": [], "active_pair": None}
    return read_json(path, {"active": False, "top_pairs": [], "active_pair": None})


# --- TIME MACHINE ---
@router.post("/api/time_machine/run")
async def run_time_machine(req: dict, _: None = Depends(require_control_access)):
    if state.time_machine is None:
        return degraded("Time machine")
    try:
        scenario = req.get("scenario", "2022_crypto_winter")
        return await asyncio.to_thread(state.time_machine.run_stress_test, scenario)
    except Exception as e:
        return degraded("Time machine", str(e))


@router.get("/api/time_machine/report")
async def get_tm_report():
    path = DATA_DIR / "time_machine_report.json"
    if not path.exists():
        return {"status": "IDLE"}
    return read_json(path, {"status": "DEGRADED"})


# --- MACRO DESK ---
@router.get("/api/macro/state")
async def get_macro_state():
    if state.macro_engine is None:
        return degraded(
            "Macro engine", regime="UNKNOWN", color="gray",
            vix=None, us10y=None, dxy=None, as_of={},
            rotation="Not connected: macro engine unavailable",
            source="FRED daily series: VIXCLS, DGS10, DTWEXBGS",
        )
    try:
        return await asyncio.to_thread(state.macro_engine.get_regime)
    except Exception as e:
        return degraded(
            "Macro engine", str(e), regime="UNKNOWN", color="gray",
            vix=None, us10y=None, dxy=None, as_of={},
            rotation="Not connected: FRED fetch failed",
        )


# --- SATELLITE LAYER (ALT DATA) ---
@router.get("/api/alt_data/feed")
async def get_alt_feed():
    if state.satellite_engine is None:
        return []
    # Threaded: RSS fetches must never block the ASGI event loop.
    try:
        await asyncio.to_thread(state.satellite_engine.generate_feed)
        feed_path = DATA_DIR / "satellite_feed.json"
        if not feed_path.exists():
            return []
        with open(feed_path, "r", encoding="utf-8") as f:
            data = json.load(f)
            return data if isinstance(data, list) else []
    except Exception:
        return []


# --- VOLATILITY DESK ---
@router.get("/api/vol/surface")
async def get_vol_surface(
    spot: float = Query(65000.0, gt=0, le=1e9),
    iv: float = Query(0.45, gt=0, le=10),
):
    try:
        from python.quantcore.vol.black_scholes import VolSurface
        return VolSurface.generate_surface(spot, iv)
    except Exception as e:
        return degraded("Volatility desk", str(e), spot=spot, iv=iv)


@router.get("/api/vol/chain")
async def get_options_chain(
    spot: float = Query(65000.0, gt=0, le=1e9),
    iv: float = Query(0.45, gt=0, le=10),
    T_days: int = Query(30, ge=1, le=3650),
):
    try:
        from python.quantcore.vol.black_scholes import BlackScholes
        T = T_days / 365.0
        r = 0.05
        strikes = np.linspace(spot * 0.9, spot * 1.1, 9)
        chain = []
        for K in strikes:
            call_p = BlackScholes.price(spot, K, T, r, iv, 'call')
            put_p = BlackScholes.price(spot, K, T, r, iv, 'put')
            call_g = BlackScholes.greeks(spot, K, T, r, iv, 'call')
            put_g = BlackScholes.greeks(spot, K, T, r, iv, 'put')
            chain.append({
                "strike": round(K, 2), "moneyness": round(K / spot, 3),
                "call_price": round(call_p, 2), "call_delta": round(call_g['delta'], 3), "call_theta": round(call_g['theta'], 2),
                "put_price": round(put_p, 2), "put_delta": round(put_g['delta'], 3), "put_theta": round(put_g['theta'], 2)
            })
        return {"spot": spot, "T_days": T_days, "chain": chain}
    except Exception as e:
        return degraded("Volatility desk", str(e), spot=spot, T_days=T_days, chain=[])


# --- ALPHA DECAY MONITOR (MLOps) ---
@router.get("/api/mlops/health")
async def get_model_health():
    if state.decay_monitor is None:
        return degraded(
            "Decay monitor", models=[], history={}, status="ERROR",
            message="Alpha decay monitor unavailable.",
        )
    try:
        results, history = await asyncio.to_thread(state.decay_monitor.evaluate_models)
        status = "OK" if results else "NO_DATA"
        message = None if results else (
            "No measured strategy evaluations are stored yet. Decay is not computed."
        )
        return {"models": results, "history": history or {}, "status": status, "message": message}
    except Exception as e:
        return degraded(
            "Decay monitor", str(e), models=[], history={}, status="ERROR",
            message="Alpha decay evaluation failed.",
        )


# --- RISK COMMITTEE GAUNTLET ---
@router.post("/api/risk/gauntlet")
async def run_gauntlet_api(req: GauntletRequest, _: None = Depends(require_control_access)):
    if state.risk_committee is None:
        return degraded("Risk committee")
    try:
        return await asyncio.to_thread(
            state.risk_committee.evaluate_strategy,
            req.strategy_name, req.observed_sr, req.num_trials, req.universe
        )
    except Exception as e:
        return degraded("Risk committee", str(e))


# --- SEED GUARD (AUTO-RESEED) ---
@router.post("/api/seed/force")
async def force_reseed(_: None = Depends(require_control_access)):
    from python.quantcore.data.seed_guard import check_and_reseed
    return await asyncio.to_thread(check_and_reseed, True, state.analytics)


@router.get("/api/seed/status")
async def seed_status():
    from python.quantcore.data.seed_guard import _load_meta, _parquet_max_age_days
    meta = _load_meta()
    return {
        "boot_count": meta.get("boot_count", 0),
        "last_seed": meta.get("last_seed", "never"),
        "last_refresh": meta.get("last_refresh", "never"),
        "last_refresh_symbols": meta.get("last_refresh_symbols", 0),
        "reseed_count": meta.get("reseed_count", 0),
        "data_age_days": round(_parquet_max_age_days(), 1),
        "max_age_days": 7,
        "max_boots": 50
    }
