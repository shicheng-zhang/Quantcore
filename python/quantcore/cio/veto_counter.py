"""Durable satellite-veto counter shared by the quant daemon and the ops API.

The quant daemon runs in its own process, so the count is kept in a small JSON
file (atomic replace) instead of an in-memory global.
"""
import json
import os

from ..paths import DATA_DIR

COUNTER_PATH = DATA_DIR / "veto_count.json"


def read_veto_count() -> int:
    try:
        with open(COUNTER_PATH, encoding="utf-8") as f:
            return int(json.load(f).get("vetoes", 0))
    except (OSError, ValueError, TypeError, json.JSONDecodeError):
        return 0


def write_veto_count(count: int) -> None:
    COUNTER_PATH.parent.mkdir(parents=True, exist_ok=True)
    tmp = COUNTER_PATH.with_suffix(".json.tmp")
    with open(tmp, "w", encoding="utf-8") as f:
        json.dump({"vetoes": int(count)}, f)
        f.flush()
        os.fsync(f.fileno())
    os.replace(tmp, COUNTER_PATH)


def increment_veto() -> int:
    count = read_veto_count() + 1
    try:
        write_veto_count(count)
    except OSError:
        pass
    return count
