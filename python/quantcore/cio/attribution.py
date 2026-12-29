from ..logging_config import get_logger
from .veto_counter import read_veto_count

logger = get_logger(__name__)

UNAVAILABLE_FIELDS = ["capital_protected", "execution_alpha_bps", "sharpe_30d"]
NOTES = (
    "capital_protected, execution_alpha_bps and sharpe_30d are not measured "
    "from the current ledger data and are returned as null"
)


class CIOAttributor:
    """Performance attribution that only reports measured ledger values."""

    def __init__(self, paper_broker=None):
        self.paper_broker = paper_broker

    def get_metrics(self):
        metrics = {
            "total_equity": None,
            "total_pnl": 0.0,
            "avg_slippage_bps": None,
            "execution_alpha_bps": None,
            "vetoes_triggered": read_veto_count(),
            "capital_protected": None,
            "sharpe_30d": None,
            "trades_executed": 0,
            "unavailable": list(UNAVAILABLE_FIELDS),
            "notes": NOTES,
        }

        if self.paper_broker is None:
            return metrics

        try:
            state = self.paper_broker.ledger.get_state()
            cash = float(state["cash"])
            initial = float(state["initial_cash"])
            cost_basis = sum(float(qty) * float(avg_cost) for _, qty, avg_cost in state["positions"])
            metrics["total_equity"] = round(cash + cost_basis, 2)
            metrics["total_pnl"] = round(cash + cost_basis - initial, 2)

            rows = self.paper_broker.ledger.get_recent_trades(1000)
            metrics["trades_executed"] = len(rows)
            slips = [float(t[5]) for t in rows if len(t) > 5 and t[5] is not None]
            if slips:
                metrics["avg_slippage_bps"] = round(sum(slips) / len(slips), 2)
        except Exception as e:
            logger.error(f"CIO metrics ledger error: {e}")
            metrics["error"] = str(e)

        return metrics
