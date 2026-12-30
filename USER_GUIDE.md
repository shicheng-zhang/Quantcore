# User Guide

This guide walks you through installing, launching, and using QuantCore.

## Requirements

- Linux (tested on Ubuntu / WSL2)
- C11 compiler and `make` (`build-essential` on Debian/Ubuntu)
- OpenSSL and SQLite 3 development headers (`libssl-dev`, `libsqlite3-dev`)
- Optional: `libcurl4-openssl-dev` to build online data fetching

The runtime needs no Python and no virtual environment.

## Installation

```bash
sudo apt-get install -y build-essential libssl-dev libsqlite3-dev
make
```

## First launch

Start the server with the launcher:

```bash
./build/quantcore-run
```

It finds the project folder, picks a free port (8000 by default), waits until the server answers, and opens the web UI in your browser. Press Ctrl+C to stop. Options: `--port N`, `--host H`, `--no-browser`, `--help`. You can also use `make run`.

To start the bare server, run it from the repository root so the default `data/` and `web/` paths resolve:

```bash
./build/quantcore serve
```

Open http://127.0.0.1:8000. Server options:

```bash
./build/quantcore serve --host 127.0.0.1 --port 8000 --data data --web web
```

`--root DIR` sets the project root for supervisor child processes.
`QUANTCORE_DATA_DIR` and `QUANTCORE_ROOT` set the default paths.
Check the server with `curl http://127.0.0.1:8000/api/health`.

Local data comes from the shipped daily CSVs in `data/csv/equities/`
(AMD, BA, BTC-USD, ETH-USD, GLD, INTC, IWM, LMT, MU, NVDA, QQQ, SPY, TLT, TSM).
Online Stooq/Yahoo/FRED/RSS fetch builds only with libcurl headers
(`QC_HAVE_CURL`) and is degraded offline.

Other commands:

| Command | Action |
|---|---|
| `quantcore engine [--duration-ms N]` | Run the simulated Nexus engine |
| `quantcore hivemind` | Run the Hive-Mind daemon |
| `quantcore surveil` | Run the surveillance daemon |
| `quantcore supervisor start\|stop\|status <nexus\|hivemind\|surveillance>` | Manage child processes |
| `quantcore ledger-verify <path>` | Verify an audit chain file |
| `quantcore paper state\|reset\|order SYMBOL SIDE QTY ALGO [--price P] [--simulate]` | Paper ledger from the CLI |
| `quantcore version` | Print the version |

The old `setup.sh`, `run_web.sh`, `start_firm.sh`, and `infra_tui.py` scripts
are part of the legacy stack and are not used by the C server.

## The dashboard

Open http://127.0.0.1:8000. Top bar: `⌘K`/ `Ctrl+K` command palette (jump
anywhere, `>action`), `/` quick symbol jump, `◫▭▢` density
(`compact/comfortable/spacious`), `◐` theme `light/dark`, sidebar `280px`
with filter, `★` favorites, recent. The footer shows latency, audit status,
symbol count, and UTC time.

Keyboard: `G D` Dashboard, `G P` Paper, `G T` Day Trading, `G N` Nexus,
`G S` Signals, `Alt+T/D/Y` theme/density/copy, `?` help, `Esc` close.
Tables: click header to sort, `dblclick` row to copy. `R` refreshes current
view. `Y` copies link. Preferences persist in `localStorage` (`qc_prefs`,
`qc_favs`, `qc_recent`).

Navigation is grouped by function:

- **Command Center** — Dashboard, Paper Desk, CIO War Room, Signals
- **Alpha & Research** — Trends, Predictions, Backtest Lab, Volatility Desk,
  Alpha Lab, StatArb Crucible, Research Lab
- **Execution & Simulation** — Execution Algos, Day Trading Desk
- **Infrastructure** — Hive-Mind, Institutional Ops, Satellite Lab, Macro Desk
- **Lab** — Nexus Engine, RL Execution, Level 4 Sim, Alpha Decay, Time Machine

Toggle **PRO / LEARN** mode in the top-right. LEARN mode highlights concepts
and opens a mini-wiki explaining each term.

## Paper trading

QuantCore ships paper-only. The Paper Desk simulates fills with an
Almgren-Chriss slippage model and records every fill in a SQLite ledger
(`data/paper_broker.db`). No real capital is at risk. Orders reject when no
mark price exists, and new positions are rejected after the 15:55 ET flat
deadline.

## Typical workflow (day-trading)

1. Use the shipped symbols or add a CSV under `data/csv/equities/`.
2. Day Trading Desk: check `RVOL`, `GAP`, `ORB`, `VWAP ±1/2σ`, `DELTA`, and
   `POC`; note the macro gate state.
3. Trends/Predictions: pick a period (1 Day or 1 Week interval) and review
   trend signals and prediction cones.
4. Backtest Lab: run a backtest, then the Risk Gauntlet.
5. Paper-trade via Paper Desk or the Day Trading scalp ticket.
6. Monitor CIO War Room and Nexus telemetry.

Classic research workflow: Trends → Predictions → Backtest → Gauntlet →
Paper → CIO.

## What is real vs. simulated

See the transparency table in `README.md`. In short: the research math
(backtester, HRP, DSR, Black-Scholes) and historical CSV data are real; the
microstructure flow, macro stress overlays, and several ops desks are
clearly-labelled simulations.
