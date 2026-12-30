# QuantCore Stability Plan

## Objective

Keep local operation reproducible, data available offline, processes able to
start and stop predictably, and every change covered by the C test suite.

## Delivery order

1. Build one C binary with zero warnings and C-only dependencies.
2. Serve local CSV data first; keep online feeds optional and degraded-safe.
3. Guard control endpoints (same-origin, loopback or control token).
4. Run the stability gate before every change is declared done.

## Operating defaults

- Paper-only trading; no credential persistence.
- Local CSV history is served first; online fetch needs libcurl
  (`QC_HAVE_CURL`) and fails safe when absent.
- Risk limits and config defaults are compiled in; no config file is read
  (the legacy `config/system.yaml` is in the backup folder).
- Runtime artifacts belong under `data/` and are not source inputs.
- Static pages are served from `web/static/pages/`; there is no template
  engine and no WebSocket (tape polls `/api/tape` every 2 s).
- Control endpoints require same-origin and loopback or
  `QUANTCORE_CONTROL_TOKEN`.

## Stability gate

```bash
bash scripts/verify_stability.sh
```

The gate does a clean C build, runs `make test` (9 test programs,
10,234 checks, 0 failures, 0 compile warnings), and runs `git diff --check`.

## Known limits

- Online provider, RSS, and FRED fetch code is not compiled without libcurl
  headers, so those paths are untested here.
- Alpaca endpoints are intentionally degraded offline.
- `Max` in Trends is capped at 6,000 daily bars per symbol.
- Mobile layout has not been checked in a browser.
