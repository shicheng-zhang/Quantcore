"""Safe file-backed runtime state helpers."""
from __future__ import annotations

import json
import os
from pathlib import Path
from tempfile import NamedTemporaryFile
from typing import Any

from fastapi.responses import JSONResponse


def read_json(path: str | Path, default: Any) -> Any:
    try:
        with open(path, encoding="utf-8") as file:
            return json.load(file)
    except (OSError, json.JSONDecodeError):
        return default


def write_json_atomic(path: str | Path, value: Any) -> None:
    target = Path(path)
    target.parent.mkdir(parents=True, exist_ok=True)
    with NamedTemporaryFile("w", encoding="utf-8", dir=target.parent, delete=False) as file:
        json.dump(value, file, indent=2)
        file.flush()
        os.fsync(file.fileno())
        temporary = file.name
    os.replace(temporary, target)


def degraded(component: str, detail: str | None = None, status_code: int = 503, **extra) -> JSONResponse:
    """Non-2xx response for an unavailable component.

    Keeps the ``error`` key (and any fallback fields) so existing dashboard
    code can still read the body, while monitoring sees a failure status.
    """
    payload = {"error": detail or f"{component} unavailable", "degraded": True}
    payload.update(extra)
    return JSONResponse(status_code=status_code, content=payload)


def degraded_list(status_code: int = 503) -> JSONResponse:
    """Unavailable response for endpoints whose clients expect a JSON array."""
    return JSONResponse(status_code=status_code, content=[])
