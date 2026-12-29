"""Macro regime from real FRED series (VIXCLS, DGS10, DTWEXBGS).

No synthetic values are generated. Values come from FRED's public CSV export
(no API key needed) and are cached for one hour. If FRED is unreachable and
no cache exists, the engine returns status NOT_CONNECTED with null values.
"""
import csv
import io
import json
import os
import time
from pathlib import Path

import requests

from ..logging_config import get_logger
from ..paths import DATA_DIR

logger = get_logger(__name__)

SERIES = {"vix": "VIXCLS", "us10y": "DGS10", "dxy": "DTWEXBGS"}
FRED_CSV_URL = "https://fred.stlouisfed.org/graph/fredgraph.csv?id={}"
CACHE_TTL_SECONDS = 3600
CACHE_FILE = DATA_DIR / "macro_fred.json"
SOURCE = "FRED daily series: VIXCLS, DGS10, DTWEXBGS"


def _classify(vix: float, us10y: float, dxy: float):
    # Fixed-threshold heuristic, not an econometric model.
    if vix > 25 or us10y > 5.0:
        return "RISK-OFF", "red", "Defensive rotation: cash and gold"
    if us10y < 3.5 and dxy < 102:
        return "STAGFLATION", "yellow", "Rotate to commodities"
    return "RISK-ON", "green", "No defensive rotation"


class MacroEngine:
    def __init__(self, cache_file=None, ttl_seconds: int = CACHE_TTL_SECONDS, timeout: float = 6.0):
        self.cache_file = Path(cache_file) if cache_file is not None else Path(CACHE_FILE)
        self.ttl_seconds = ttl_seconds
        self.timeout = timeout

    def _fetch_series(self, series_id: str) -> dict:
        resp = requests.get(
            FRED_CSV_URL.format(series_id),
            timeout=self.timeout,
            headers={"User-Agent": "QuantCore/1.2"},
        )
        resp.raise_for_status()
        reader = csv.reader(io.StringIO(resp.text))
        header = next(reader, None)
        if not header or len(header) < 2:
            raise ValueError(f"Unexpected FRED CSV header for {series_id}")
        last_date, last_value = None, None
        for row in reader:
            if len(row) < 2:
                continue
            date_s, value_s = row[0].strip(), row[1].strip()
            if not date_s or value_s in ("", ".", "NA"):
                continue
            try:
                value = float(value_s)
            except ValueError:
                continue
            last_date, last_value = date_s, value
        if last_value is None:
            raise ValueError(f"No observations for FRED series {series_id}")
        return {"value": last_value, "date": last_date}

    def _load_cache(self):
        try:
            with open(self.cache_file, encoding="utf-8") as f:
                data = json.load(f)
            if isinstance(data, dict) and isinstance(data.get("series"), dict):
                return data
        except (OSError, json.JSONDecodeError):
            pass
        return None

    def _save_cache(self, series: dict) -> None:
        try:
            self.cache_file.parent.mkdir(parents=True, exist_ok=True)
            tmp = str(self.cache_file) + ".tmp"
            with open(tmp, "w", encoding="utf-8") as f:
                json.dump({"fetched_at": time.time(), "series": series}, f)
            os.replace(tmp, self.cache_file)
        except OSError as e:
            logger.warning("Macro cache write failed: %s", e)

    def _get_series(self):
        cache = self._load_cache()
        now = time.time()
        age = now - float(cache.get("fetched_at", 0)) if cache else None
        if cache and age is not None and age < self.ttl_seconds:
            return cache["series"], "OK", 0.0

        try:
            fetched = {key: self._fetch_series(series_id) for key, series_id in SERIES.items()}
            self._save_cache(fetched)
            return fetched, "OK", 0.0
        except Exception as e:
            logger.warning("FRED fetch failed: %s", e)
            if cache:
                return cache["series"], "CACHED", max(0.0, float(age or 0.0))
            return None, "NOT_CONNECTED", None

    def get_regime(self) -> dict:
        series, status, age = self._get_series()
        if series is None:
            return {
                "status": "NOT_CONNECTED",
                "regime": "UNKNOWN",
                "color": "gray",
                "vix": None,
                "us10y": None,
                "dxy": None,
                "as_of": {},
                "rotation": "Not connected: no FRED data available",
                "source": SOURCE,
                "model_note": "Fixed-threshold heuristic on FRED daily closes. "
                              "FRED is unreachable and no cached values exist, so no regime is shown.",
            }

        try:
            vix = round(float(series["vix"]["value"]), 2)
            us10y = round(float(series["us10y"]["value"]), 2)
            dxy = round(float(series["dxy"]["value"]), 2)
            as_of = {key: series[key]["date"] for key in SERIES}
        except (KeyError, TypeError, ValueError) as e:
            logger.warning("Macro cache is malformed: %s", e)
            return {
                "status": "NOT_CONNECTED",
                "regime": "UNKNOWN",
                "color": "gray",
                "vix": None,
                "us10y": None,
                "dxy": None,
                "as_of": {},
                "rotation": "Not connected: no usable FRED data available",
                "source": SOURCE,
                "model_note": "Cached FRED values could not be parsed, so no regime is shown.",
            }

        regime, color, rotation = _classify(vix, us10y, dxy)
        note = (
            "Fixed-threshold heuristic: VIX > 25 or US 10Y > 5% is RISK-OFF; "
            "US 10Y < 3.5% and DXY < 102 is STAGFLATION. Not an econometric model."
        )
        if status == "CACHED":
            minutes = int((age or 0) // 60)
            note += f" Showing cached FRED data ({minutes} min old); live fetch failed."

        return {
            "status": status,
            "regime": regime,
            "color": color,
            "vix": vix,
            "us10y": us10y,
            "dxy": dxy,
            "as_of": as_of,
            "rotation": rotation,
            "source": SOURCE,
            "model_note": note,
        }
