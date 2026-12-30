# QuantCore 1.2.1

QuantCore is an open-source quantitative research and simulation platform. It is released under the MIT License. Contributions are welcome, and the project is maintained as a community-driven portfolio piece and educational tool. **No real capital is ever at risk.**

## Status

**1.2.1** now runs as a single C11 server, engine, and HTTP API (`src/`, `include/`, `tests/`). The browser UI stays HTML, CSS, and JS. `make test` runs the full C test suite in CI on every push.

Advanced modules are works in progress — see `ROADMAP.md`. The previous Python/C++ stack, old build trees, old data files, and the one-time conversion tools are moved out of the repository to `../Quantcore-backup/`; they are not required to run the server.

## Overview

QuantCore is a modular quantitative research, simulation, paper-trading, and execution platform. One C binary provides the research math, risk engine, paper broker, simulated microstructure engine, SQLite storage, HTTP/1.1 server, supervisor, and CLI. The browser dashboard is static HTML plus JS that calls the JSON API and polls for updates.

### Goals

- Reproducible quantitative research
- Reliable backtesting (no look-ahead, correct DSR)
- Paper trading with unified Almgren-Chriss slippage
- Day-trading edge: RVOL, ORB, VWAP bands, delta & queue imbalance, macro gating
- Modular architecture + operational transparency (real vs. synthetic disclosed)

## Features

- **Unified C codebase** — research math, risk, broker, engine, HTTP server, supervisor, and CLI build into one binary (`build/quantcore`) with SQLite 3 + OpenSSL + pthread only; libcurl is optional for online feeds.
- **Offline-first data** — daily CSVs in `data/csv/equities/` (14 symbols converted once from the parquet seed data), atomic JSON caches and reports, SQLite paper ledger and tick store; online Stooq/Yahoo/FRED/RSS fetch builds only with `QC_HAVE_CURL`.
- **Research and risk** — HRP (fixed weight order), Deflated Sharpe Ratio, cross-sectional momentum backtester, StatArb, lead-lag alpha scan, prediction suite, Risk Gauntlet, Alpha Decay monitor, Time Machine replay.
- **Execution and paper trading** — session-aware risk gate (flat deadline 15:55 ET, loss limits), unified Almgren-Chriss slippage, MARKET/VWAP/TWAP execution algos, SQLite paper broker, CIO metrics.
- **Nexus simulated microstructure** — SPSC queue, price-keyed order book, microstructure sim, ghost exchange + stress trigger, institutional SOR, heuristic RL execution policy, audit hash chain with restart resume, 605-byte packed HiveMind state.
- **Research extras** — day-trading desk (Wilder RSI/ATR, ORB, RVOL), macro regime classifier with FRED cache, C lexicon sentiment + satellite feed store, stat-arb daemon with sentiment veto, seed guard.
- **Web dashboard** — 22 static HTML pages in `web/static/pages/` and JS in `web/static/js/`; command palette, themes, density, sortable tables; JSON API with 80+ routes; `console.js` polls `/api/tape` every 2 s; local-only control guard with `QUANTCORE_CONTROL_TOKEN`.

## Quick start

```bash
sudo apt-get install -y build-essential libssl-dev libsqlite3-dev
make                       # builds build/libquantcore.a, build/quantcore, build/quantcore-run
./build/quantcore-run         # starts the server on a free port and opens the browser
```

The launcher finds the project folder, waits until the server answers, and opens the web UI. Press Ctrl+C to stop it. Options: `--port N`, `--host H`, `--no-browser`, `--help`. You can also use `make run`.

Run from the repository root so the default `data/` and `web/` paths resolve. Options: `serve --host H --port N --data DIR --web DIR --root DIR`. Set `QUANTCORE_DATA_DIR` or `QUANTCORE_ROOT` to change the default paths. Set `QUANTCORE_CONTROL_TOKEN` to allow remote control endpoints; loopback control is allowed by default. Online data fetching (Stooq/Yahoo/FRED/RSS) needs libcurl headers (`libcurl4-openssl-dev`) and builds only with `QC_HAVE_CURL`; offline mode uses the shipped daily CSVs in `data/csv/equities/` (14 symbols converted once from the parquet seed data) and cached JSON.

Other commands: `quantcore engine`, `hivemind`, `surveil`, `supervisor start|stop|status <nexus|hivemind|surveillance>`, `ledger-verify <path>`, `paper state|reset|order SYMBOL SIDE QTY ALGO [--price P] [--simulate]`, `version`.

Seed data: daily CSVs in `data/csv/equities/` (14 symbols) let a fresh checkout work offline. Runtime databases, logs, and ledgers in `data/` are gitignored.

## Architecture at a glance

- **C core** — `src/`: features, session-aware risk engine, validation (DSR), Black-Scholes, backtester, HRP (fixed weight order), StatArb, alpha hunter, prediction suite, unified slippage + execution algos, paper broker + risk gate, CIO metrics.
- **C engine** — simulated microstructure engine (Nexus): SPSC queue, price-keyed limit order book, microstructure sim, ghost exchange, ghost stress trigger, institutional SOR, audit hash chain with restart resume, heuristic RL execution policy, 605-byte packed `HiveMindState` mmap.
- **C storage** — SQLite replaces DuckDB (`paper_broker.db`, tick store); daily CSVs replace runtime parquet reads; atomic JSON files for reports and UI state.
- **C server** — hand-written HTTP/1.1 server over POSIX sockets, 80+ routes, same-origin and loopback/token control guard, static files with MIME table and traversal guard, process supervisor.
- **Research extras** — day-trading desk (Wilder RSI/ATR, ORB), macro FRED regime classifier with cache, C lexicon sentiment + satellite feed, Time Machine, Risk Gauntlet, Alpha Decay monitor, stat-arb daemon with sentiment veto.
- **Web UI** — static HTML pages in `web/static/pages/` plus `web/static/js/`. `console.js` polls `/api/tape` every 2 s; there is no template engine and no WebSocket.

Known differences from the old stack: RL training endpoint returns `NOT_REQUIRED` (heuristic policy only); the C RNG differs from numpy for synthetic intraday bars; sentiment uses a C lexicon, not VADER; the YAML subset parser is not implemented (defaults are used); Alpaca and online feeds stay degraded offline.

See `ARCHITECTURE.md` for details.

## Testing

```bash
make test
```

This builds and runs 9 test programs (`test_core`, `test_data`, `test_engine`, `test_ledger`, `test_prediction`, `test_research`, `test_broker`, `test_http`, `test_phase7`): 10,234 checks, 0 failures, 0 compile warnings. CI runs the same command.

## Project status

Version 1.2.1 is the current stable release, tagged `V1.2-Stable` (C stack, day-trading-first). Some advanced modules remain `EXP`. See `RELEASES.md` for what changed and `ROADMAP.md` for what's next.

## Documentation

| File | Contents |
|---|---|
| `USER_GUIDE.md` | Install, launch, and use |
| `ARCHITECTURE.md` | Layers and data flow |
| `DEVELOPER_GUIDE.md` | Repo layout and how to extend |
| `CONFIGURATION.md` | Config and environment variables |
| `TROUBLESHOOTING.md` | Known issues and fixes |
| `STABILITY_PLAN.md` | Operating defaults and stability gate |
| `DATA_AUDIT.md` | Page and API data honesty audit |
| `RELEASES.md` | Release history |
| `C_CONVERSION_PLAN.md` | C conversion plan and progress log |

## What's real vs. simulated

Transparency is a core design principle. Here is exactly what is computed from real-world data versus what is synthetically generated for educational and architectural demonstration:

| Component | Status |
|---|---|
| **Backtester, DSR (Lo 2002 `T=n_obs`), HRP (inverse-variance), Black-Scholes (`rho`, dual theta/vega)** | Real math, real historical data from shipped daily CSVs (`data/csv/equities/`); online fetch builds with libcurl (`QC_HAVE_CURL`) |
| **Intraday VWAP/RVOL/Gap/Delta, Volume Profile POC/VAH/VAL, Parkinson/Garman-Klass** | Real from SQLite tick store `ticks`/`bars_1m` when present, session-anchored; synthetic intraday fallback bars are labelled |
| **Microstructure (`OBI`, `queue_imbalance`, `kyle_lambda`, `VPIN`, `effective_spread`)** | Real formulas, synthetic order flow until L2 depth is subscribed |
| **Satellite RSS Feed** | Real financial RSS (CNBC, MarketWatch) + C lexicon scorer when libcurl is built; cached feed or offline state otherwise |
| **Paper Broker Fills** | Filled at a live or local CSV mark price (else rejected as `NO_MARKET_PRICE`); mock prices only with an explicit `simulate` request or `--simulate` flag and `price_source: "simulated"`. Almgren-Chriss slippage (`η=0.15`, MARKET×3.0/VWAP×0.43/TWAP×1.2) plus the C risk gate |
| **Nexus LOB & Bookmap** | Order-book logic real (quantized map, walk-back), flow synthetic Poisson `500(1+10σ)` |
| **Macro Desk & Time Machine** | Macro shows cached or live FRED values (`NOT_CONNECTED` offline); Time Machine replays cached daily closes of BTC-USD/SPY, and strategy mode uses a fixed-seed shock overlay labelled as synthetic |
| **RL Execution Policy** | Heuristic policy with documented thresholds in `src/rl_policy.c`; `/api/rl/train` returns `NOT_REQUIRED` |
| **Audit Ledger** | SHA-256 chain truncated to 64 bits + `prev_hash` + `flock()` cross-process lock + rotation marker (order-verified, NOT full 256-bit tamper-evident) |
| **Tick Store** | SQLite `ticks`/`bars_1m`/`tod_volume` (1m → 5m/15m aggregation, 24-bin profile) |

## Disclaimer

QuantCore is an educational and research tool, not investment advice. Paper trading only — no live-broker defaults, and no real capital is ever at risk.
