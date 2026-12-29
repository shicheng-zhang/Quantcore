import sys
import os
import pytest
sys.path.insert(0, os.path.abspath(os.path.join(os.path.dirname(__file__), '..')))
from python.quantcore.broker.paper_broker import PaperBroker

@pytest.fixture
def broker(tmp_path):
    db_path = str(tmp_path / "test_broker.duckdb")
    # session_rules=False keeps the flat deadline disabled so fills are not
    # tied to the wall-clock time when the test runs.
    return PaperBroker(db_path=db_path, session_rules=False)

def test_buy_order_success(broker):
    res = broker.submit_order("AAPL", "BUY", 10, "MARKET", live_price=225.50)
    assert res["status"] == "FILLED"
    assert res["qty"] == 10
    assert res["price_source"] == "caller_price"
    state = broker.ledger.get_state()
    assert state["cash"] < 1000000.0

def test_buy_order_rejection_insufficient_funds(broker):
    # Drain cash by buying a massive amount
    broker.ledger.execute_fill("AAPL", "BUY", 1000000, 100, 0, 0) 
    res = broker.submit_order("TSLA", "BUY", 100, "MARKET", live_price=245.0)
    assert res["status"] == "REJECTED"
    assert "INSUFFICIENT" in res["reason"]


def test_fill_charges_slippage_once(broker):
    """The impacted fill price is the complete slippage charge."""
    res = broker.submit_order("AAPL", "BUY", 10, "MARKET", live_price=225.50)
    assert res["status"] == "FILLED"
    expected_cash = 1_000_000.0 - (10 * res["fill_price"])
    assert broker.ledger.get_state()["cash"] == pytest.approx(expected_cash)


def test_rejects_naked_short_and_invalid_quantity(broker):
    assert broker.submit_order("AAPL", "SELL", 1, "MARKET", live_price=225.50)["reason"] == "INSUFFICIENT_POSITION"
    assert broker.submit_order("AAPL", "BUY", 0, "MARKET", live_price=225.50)["reason"] == "INVALID_QUANTITY"


def test_rejects_without_market_price(broker):
    res = broker.submit_order("NO_SUCH_TICKER", "BUY", 10, "MARKET")
    assert res["status"] == "REJECTED"
    assert res["reason"] == "NO_MARKET_PRICE"


def test_simulate_mode_is_labelled(broker):
    res = broker.submit_order("AAPL", "BUY", 10, "MARKET", simulate=True)
    assert res["status"] == "FILLED"
    assert res["price_source"] == "simulated"
