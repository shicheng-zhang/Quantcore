# Architecture

QuantCore 1.2.1 is one C11 binary (`build/quantcore`) plus a static browser UI.
All server-side code is C. The browser code is HTML, CSS, and JS.

## Layers

1. **Data** — daily CSVs in `data/csv/equities/` (14 symbols) are the primary
   offline source. `src/provider.c` parses CSV and, when built with
   `QC_HAVE_CURL`, fetches Stooq/Yahoo daily bars. `src/market_data.c` loads
   price matrices (cap 6,000 daily bars per symbol) for research. The SQLite
   tick store (`src/tick_store.c`) holds `ticks`, `bars_1m`, and `tod_volume`
   (1m → 5m/15m aggregation, 24-bin volume profile). `src/macro.c` reads FRED
   series (`VIXCLS`, `DGS10`, `DTWEXBGS`) with a 1-hour JSON cache, and
   `src/alt_data.c` reads RSS headlines with a C lexicon scorer.
2. **Storage** — SQLite 3 (`data/paper_broker.db`) for the paper ledger and
   tick store; atomic JSON files for reports and UI state under `data/`;
   memory-mapped 605-byte `HiveMindState` (`data/hivemind.dat`); append-only
   audit chain (`data/audit_ledger.bin`). JSON caches include
   `data/macro_fred.json` and `data/satellite_feed.json`.
3. **C core and research** — `feature_engine.c`, `risk_engine.c`,
   `validation.c`, `black_scholes.c`, `backtester.c`, `portfolio.c` (HRP
   inverse-variance, original asset order), `stat_arb.c`, `alpha_hunter.c`,
   `prediction.c`, `slippage.c`, `exec_algos.c`, `broker.c`, `cio.c`,
   `day_trading.c`, `time_machine.c`.
4. **C engine (Nexus)** — `order_book.c`, `spsc_queue.c` (pthread-mutex
   producer, lock-free single consumer), `microstructure.c`, `ghost_exchange.c`,
   `institutional_ops.c`, `rl_policy.c` (heuristic policy), `audit_ledger.c`
   (SHA-256 chain truncated to 64 bits, `prev_hash`, `flock()`, rotation
   marker), `hivemind.c`, `hivemind_daemon.c`, `engine_main.c`.
5. **C server and API** — `http_server.c` (HTTP/1.1 over POSIX sockets),
   `json.c`, `security.c` (same-origin check; loopback or
   `QUANTCORE_CONTROL_TOKEN` for control routes), `api.c` and `api_extra.c`
   (56 JSON routes), `pages.c` (serves `web/static/pages/*.html`),
   `supervisor.c` (child PIDs for `nexus`, `hivemind`, `surveillance`).
6. **Browser UI** — 22 static HTML pages in `web/static/pages/`, JS in
   `web/static/js/` (`app.js`, `console.js`, `console-init.js`, vendored
   Plotly and Tailwind), and `web/static/css/style.css`. There is no template
   engine. Pages load data with `fetch()` from `/api/*`; `console.js` polls
   `/api/tape` every 2 s (no WebSocket).

## Data flow

```
Daily CSVs data/csv/equities/ (+ optional online fetch with QC_HAVE_CURL)
  -> CSV parser and price matrix (6,000 daily bar cap)
  -> SQLite tick store / paper ledger
  -> feature and research math (C)
  -> risk gate (session-aware: loss limits, trades/day, flat deadline 15:55 ET)
  -> paper broker / execution algos (Almgren-Chriss, MARKET/VWAP/TWAP)
  -> HTTP JSON API (56 routes) + static HTML pages (poll /api/tape every 2 s)
```

## Inter-process communication

The Hive-Mind bridge is a packed 605-byte memory-mapped struct
(`data/hivemind.dat`). The C header checks the layout at compile time. The
engine audit chain (`data/audit_ledger.bin`) uses `flock()` and a rotation
marker.

## Process management

`quantcore supervisor start|stop|status <nexus|hivemind|surveillance>` tracks
child processes and writes `data/runtime/supervisor.json`. The supervisor stops
processes by exact PID.

## Key directories

```
src/         C sources (core, engine, server, API, CLI)
include/     C headers (quantcore/ and nexus/)
tests/       C test programs (make test)
web/static/    Served pages, JS, and CSS
data/csv/      Shipped daily CSV seed data (14 symbols)
data/          Runtime databases, caches, and logs (gitignored)
```

The old Python/C++ stack, old templates and backend, old build trees, old
data files, `config/system.yaml`, and the one-time Python conversion tools
are moved out of the repository to `../Quantcore-backup/legacy-files-2026-12-29/`.
They are not built or used by the C server.
