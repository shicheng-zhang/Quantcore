"""Paper broker orders must pass through the C++ RiskEngine when it is built."""
import sys
from pathlib import Path

import pytest

_QC_PKG = Path(__file__).resolve().parent.parent / "python"
if str(_QC_PKG) not in sys.path:
    sys.path.insert(0, str(_QC_PKG))

quantcore_cpp = pytest.importorskip(
    "quantcore.quantcore_cpp",
    reason="quantcore_cpp not built — run setup.sh to build it",
)

import time as _time

from python.quantcore.broker.paper_broker import PaperBroker


def _broker(tmp_path, **risk_cfg):
    cfg = {"max_position_pct": 0.05}
    cfg.update(risk_cfg)
    return PaperBroker(
        db_path=str(tmp_path / "risk.duckdb"),
        session_rules=False,
        risk_config=cfg,
    )


def test_order_over_concentration_is_rejected(tmp_path):
    broker = _broker(tmp_path)
    # $1M equity, 5% cap = $50k. 1000 * 400 = $400k -> reject.
    res = broker.submit_order("AMD", "BUY", 1000, "MARKET", live_price=400.0)
    assert res["status"] == "REJECTED"
    assert res["reason"] == "RISK_REJECT"
    assert "exceeds limit" in res["detail"]
    assert broker.ledger.get_state()["positions"] == []


def test_order_within_limits_passes_risk_gate(tmp_path):
    broker = _broker(tmp_path)
    res = broker.submit_order("AMD", "BUY", 10, "MARKET", live_price=400.0)
    assert res["status"] == "FILLED"
    assert res["risk_check"] == "passed"


def test_daily_trade_limit_blocks_after_cap(tmp_path):
    broker = _broker(tmp_path, max_trades_per_day=1)
    first = broker.submit_order("AMD", "BUY", 10, "MARKET", live_price=400.0)
    assert first["status"] == "FILLED"
    res = broker.submit_order("AMD", "BUY", 10, "MARKET", live_price=400.0)
    assert res["status"] == "REJECTED"
    assert res["reason"] == "RISK_REJECT"
    assert "Max trades per day" in res["detail"]


def test_flat_deadline_blocks_new_position(tmp_path, monkeypatch):
    broker = _broker(tmp_path)
    core = broker._core
    cfg = core.RiskConfig()
    cfg.max_position_pct = 0.05
    cfg.flat_deadline_ns = (15 * 3600 + 55 * 60) * 10**9
    broker.risk_engine = core.RiskEngine(cfg, core.EventBus())

    # Pin the broker timestamp to 16:00 local, after the 15:55 deadline.
    monkeypatch.setattr(_time, "time_ns", lambda: 16 * 3600 * 10**9)
    res = broker.submit_order("AMD", "BUY", 10, "MARKET", live_price=400.0)
    assert res["status"] == "REJECTED"
    assert res["reason"] == "RISK_REJECT"
    assert "Flat deadline" in res["detail"]
