"""CIO metrics must report only values that are measured from the ledger."""
import asyncio
import json

import pytest

from web.backend import state
from web.backend.api import ops


class _StubLedger:
    def get_state(self):
        return {
            "cash": 995_000.0,
            "initial_cash": 1_000_000.0,
            "positions": [("AMD", 10.0, 400.0)],
        }

    def get_recent_trades(self, limit=1000):
        return [
            ("t1", "AMD", "BUY", 10.0, 401.0, 5.5, 0.0),
            ("t2", "AMD", "SELL", 10.0, 402.0, 3.5, 0.0),
        ]


class _StubBroker:
    ledger = _StubLedger()


def test_cio_metrics_returns_only_measured_values(monkeypatch):
    monkeypatch.setattr(state, "paper_broker", _StubBroker())
    m = asyncio.run(ops.get_cio_metrics())

    # realized pnl = cash + cost basis - initial = 995,000 + 4,000 - 1,000,000
    assert m["total_pnl"] == pytest.approx(-1000.0)
    assert m["avg_slippage_bps"] == pytest.approx(4.5)
    assert m["trades_executed"] == 2
    assert isinstance(m["vetoes_triggered"], int)

    # Unmeasured fields must be null, not invented numbers.
    assert m["sharpe_30d"] is None
    assert m["capital_protected"] is None
    assert m["execution_alpha_bps"] is None
    assert set(m["unavailable"]) == {"capital_protected", "execution_alpha_bps", "sharpe_30d"}


def test_cio_metrics_handles_missing_broker(monkeypatch):
    monkeypatch.setattr(state, "paper_broker", None)
    resp = asyncio.run(ops.get_cio_metrics())
    assert resp.status_code == 503
    m = json.loads(resp.body)
    assert m["error"] == "Broker unavailable"
    assert m["sharpe_30d"] is None
