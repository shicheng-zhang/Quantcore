"""Repository paths resolved from this file, not the working directory."""
import os
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[2]
DATA_DIR = Path(os.environ.get("QUANTCORE_DATA_DIR", REPO_ROOT / "data"))
EQUITY_DIR = DATA_DIR / "raw" / "equities"
