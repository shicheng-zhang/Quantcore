/* Alt-data layer: C lexicon sentiment + satellite news feed store
 * (ports of python/quantcore/alt_data/satellite.py and nlp/vader_engine.py).
 *
 * Decision D5: VADER's full lexicon/package is not available in C, so a small
 * finance lexicon with negation handling replaces it. Scores use VADER's
 * normalization shape, s / sqrt(s^2 + 15), clamped to [-1, 1]; values are not
 * VADER-identical.
 *
 * Live RSS fetch is built only with QC_HAVE_CURL. Offline, the feed returns
 * the persisted <data_dir>/satellite_feed.json or an empty array.
 */
#ifndef QUANTCORE_ALT_DATA_H
#define QUANTCORE_ALT_DATA_H

#include "json.h"
#include <stddef.h>

/* Compound sentiment in [-1, 1]. */
double qc_sentiment_score(const char *text);

/* Confidence in [0.50, 0.99] from polarity, neutral ratio and text length. */
double qc_sentiment_confidence(const char *text, double compound);

/* Scores a headline, stores it at the front of satellite_feed.json (max 50
 * items, deduplicated by headline) and returns the item JSON in out (if not
 * NULL). Returns 0, or -1 on I/O or argument error. */
int qc_satellite_ingest(const char *data_dir, const char *headline, const char *source,
                        qc_sb_t *out);

/* GET /api/alt_data/feed: returns the stored JSON array, or []. */
int qc_satellite_feed_json(const char *data_dir, qc_sb_t *out);

#endif /* QUANTCORE_ALT_DATA_H */
