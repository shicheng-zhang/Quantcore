"""Alpha decay monitor.

Reports only evaluations that were computed from measured strategy returns.
No synthetic decay is generated. Until a real evaluation is recorded, the
monitor returns no models and the API reports status NO_DATA.
"""
from ..paths import DATA_DIR


class DecayMonitor:
    def __init__(self):
        self.state_file = str(DATA_DIR / "alpha_health.json")
        self.history_file = str(DATA_DIR / "alpha_history.json")

    def evaluate_models(self):
        """Return stored measured evaluations only.

        No producer writes measured evaluations yet, so this is empty.
        It must never invent half-life, p-value, or Sharpe values.
        """
        return [], {}
