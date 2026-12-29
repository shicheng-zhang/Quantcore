"""Satellite Layer: live RSS news headlines scored by VADER.

Only real data is returned. There is no synthetic headline generator and no
simulated on-chain whale flow. If RSS is unreachable, the feed is empty.
Everything fails gracefully: a dead RSS endpoint must never stall or kill the feed.
"""
import json
import os
import time
from datetime import datetime

from ..logging_config import get_logger
from ..paths import DATA_DIR

logger = get_logger(__name__)


class SatelliteEngine:
    RSS_SOURCES = [
        ("CNBC Top News", "https://www.cnbc.com/id/100003114/device/rss/rss.html"),
        ("MarketWatch", "https://feeds.content.dowjones.io/public/rss/mw_topstories"),
    ]
    RSS_CACHE_SECONDS = 60

    def __init__(self):
        self.state_file = str(DATA_DIR / "satellite_feed.json")
        self._last_rss_fetch = 0
        self._rss_cache = []
        self._vader = None

    def _score_with_conf(self, text):
        """Return (compound, confidence) or (None, None) if VADER is unavailable."""
        try:
            if self._vader is None:
                try:
                    from python.quantcore.nlp.vader_engine import VaderEngine
                except ImportError:
                    from quantcore.nlp.vader_engine import VaderEngine
                self._vader = VaderEngine()
            if hasattr(self._vader, "score_with_confidence"):
                compound, conf = self._vader.score_with_confidence(text)
                return float(compound), float(conf)
            return float(self._vader.analyze(text)), None
        except Exception:
            return None, None

    def fetch_live_news(self):
        """Fetch real financial headlines via RSS with a hard timeout and 60s cache."""
        now = time.time()
        if self._rss_cache and (now - self._last_rss_fetch) < self.RSS_CACHE_SECONDS:
            return self._rss_cache

        headlines = []
        try:
            import feedparser
            import requests
            for source_name, url in self.RSS_SOURCES:
                try:
                    resp = requests.get(url, timeout=4, headers={"User-Agent": "QuantCore/1.0"})
                    if resp.status_code != 200:
                        continue
                    feed = feedparser.parse(resp.text)
                    source_items = []
                    for entry in feed.entries[:5]:
                        title = (entry.get("title") or "").strip()
                        if title:
                            source_items.append({
                                "type": "NEWS_SENTIMENT",
                                "headline": title,
                                "source": source_name,
                            })
                    if source_items:
                        headlines.extend(source_items)
                except Exception:
                    continue
        except Exception as e:
            logger.warning(f"RSS fetch error: {e}")

        self._rss_cache = headlines
        self._last_rss_fetch = now
        return headlines

    def generate_feed(self, market_regime="neutral"):
        """Score live RSS headlines. Returns an empty list when no news is available."""
        feed = []
        for news in self.fetch_live_news():
            score, conf = self._score_with_conf(news["headline"])
            feed.append({
                "type": "NEWS_SENTIMENT",
                "timestamp": datetime.now().isoformat(),
                "headline": news["headline"],
                "source": news["source"],
                "sentiment_score": round(score, 3) if score is not None else None,
                "confidence": round(conf, 3) if conf is not None else None,
                "entities": ["MACRO", "LIVE"],
            })

        # Persist a deduplicated rolling window of real items only.
        existing = []
        if os.path.exists(self.state_file):
            try:
                with open(self.state_file, "r", encoding="utf-8") as f:
                    existing = json.load(f)
            except Exception:
                existing = []
        # Drop legacy synthetic items (whale flows and items without a real RSS source).
        known_sources = {name for name, _ in self.RSS_SOURCES}
        existing = [
            item for item in existing
            if isinstance(item, dict)
            and item.get("type") == "NEWS_SENTIMENT"
            and item.get("source") in known_sources
            and item.get("headline")
        ]
        try:
            combined = feed + existing
            seen_headlines = set()
            deduped = []
            for item in combined:
                headline = item.get("headline", "")
                if headline in seen_headlines:
                    continue
                seen_headlines.add(headline)
                deduped.append(item)
            with open(self.state_file, "w", encoding="utf-8") as f:
                json.dump(deduped[:50], f)
        except Exception:
            pass
        return feed
