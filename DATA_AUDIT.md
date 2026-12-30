# Data Audit — UI and API

This audit describes the C stack. Build with `make` and run
`./build/quantcore serve` from the repository root (default
http://127.0.0.1:8000).

Date: 2026-12-29
Scope: 22 pages and 56 JSON API routes (no WebSocket).

Labels used in this file:

- **Real**: computed from live data, the paper ledger, or a real external source.
- **Cached**: read from local market-data CSV files or saved engine files.
- **Model**: computed by a model from real inputs (for example Monte Carlo or Black-Scholes).
- **Simulated**: generated data or a simulated environment. Must be labelled on screen.
- **Not measured**: no value is shown (`—` or `null`). No placeholder number.
- **Not connected**: source is absent or unreachable. UI shows an offline state.
- **Removed**: was generated or hard-coded before this audit; removed or replaced.

## Changes made in this round

- Macro desk (`/macro`, `/api/macro/state`): replaced random Gaussian VIX/10Y/DXY with real
  FRED series (`VIXCLS`, `DGS10`, `DTWEXBGS`). Cached for 1 hour in `data/macro_fred.json`.
  Returns `NOT_CONNECTED` and null values when FRED is unreachable and no cache exists.
  Implemented in `src/macro.c`.
- Alt data (`/alt_data`, `/api/alt_data/feed`): removed random headlines, random sentiment
  fallback, and random whale flows. Only live RSS headlines from CNBC/MarketWatch, scored
  with a C lexicon. On-chain panel now says "Not connected". Legacy synthetic items are dropped
  from the saved feed.
- Alpha decay (`/alpha_decay`, `/api/mlops/health`): removed random drift and invented base
  metrics. Returns `NO_DATA` with an empty list until real evaluations are recorded.
- Time Machine (`/time_machine`, `/api/time_machine/*`): replays cached daily closes of
  BTC-USD (2022 crypto winter) or SPY (2020 pandemic, baseline). Removed random veto counts,
  random slippage, and the 35% "capital saved" assumption. Strategy-aware mode (Risk
  Gauntlet) uses a fixed-seed generated shock overlay and is labelled as synthetic.
- Dashboard (`/`, `/api/performance`): "TOTAL TRADES" no longer shows the `market_data`
  row count. Performance now comes from the paper ledger (trades executed, open positions,
  net P&L at cost basis, average slippage). Removed the fixed "Active Strategies = 2"
  card and the fixed "Active / All engines nominal" status. Removed the "PRO" badge.
- Nexus (`/nexus`): removed the random-walk fake order-book canvas and the fixed
  "LIVE CANVAS RENDERING" label. The page shows real telemetry or an offline state.
  Updated the outdated compiler line (no `-march=native`).
- Sim Lab (`/sim_lab`): removed fixed queue numbers (`~2,400 orders`, `74.2%`, `ACTIVE`).
  Removed auto-start of the engine from page load. Shows offline state when engine is idle.
- Footer (`base.html`, `console-init.js`): removed the fixed "System Active" label.
  Status now comes from `/api/overview` every 30 seconds.
- RL Lab (`/rl_lab`): added a clear label that the Ghost Exchange is a simulated
  environment with generated order flow.

## Pages

| Page | Route | Main endpoints | Data class | Notes |
|---|---|---|---|---|
| Dashboard | `/` | `/api/overview`, `/api/symbols`, `/api/signals`, `/api/performance` | Real + Cached + Measured ledger | Performance from paper ledger. System status from `/api/overview`. |
| Trends | `/trends` | `/api/trend/{symbol}`, `/api/symbols` | Real / Cached | Provider data, falls back to local CSV. |
| Predictions | `/predictions` | `/api/predictions/*`, `/api/paper/order` | Model over Cached | Monte Carlo cones are model output. Review metrics are measured on history. |
| Execution Algos | `/execution` | `/api/execution/simulate` | Model over Cached | Almgren-Chriss simulation on real volume profile. "Capital Saved vs Market" is modelled against a 15 bps assumption, not measured. |
| Signals | `/signals` | `/api/signals` | Real / Cached | Derived from trend analysis of cached symbols. |
| Research | `/research` | `/api/research/hrp`, `/api/research/validation` | Model over Cached | HRP and deflated Sharpe on cached symbols. |
| Backtest Lab | `/backtest` | `/api/backtest/run`, `/api/risk/gauntlet`, `/api/symbols` | Real / Cached + Model tests | Backtest runs on local data. Risk tests include model stress tests. |
| Paper Trading | `/paper` | `/api/paper/*`, `/api/alpaca/*`, `/api/trend/{symbol}` | Real ledger | Orders reject when no mark price exists. Alpaca is not connected. |
| Alpha Lab | `/alpha` | `/api/alpha/scan`, `/api/alpha/signals` | Cached / Engine output | Empty signal file returns an empty list. |
| Alpha Decay | `/alpha_decay` | `/api/mlops/health` | Not measured | No evaluations stored. Shows `NO_DATA`. |
| StatArb | `/statarb` | `/api/statarb/status`, `/api/hivemind/start_daemon`, `/api/hivemind/status` | Cached / Not connected | Daemon files absent when daemon is not running. |
| Volatility Desk | `/volatility` | `/api/vol/surface`, `/api/vol/chain` | Model | Black-Scholes from user inputs. Options smile is generated and labelled synthetic. |
| Hive-Mind | `/hivemind` | `/api/hivemind/status`, `/api/hivemind/logs`, `/api/hivemind/start_daemon` | Cached / Not connected | Reads daemon output files. Offline until daemon runs. |
| Nexus Engine | `/nexus` | `/api/nexus/telemetry`, `/api/nexus/start`, `/api/nexus/logs`, `/api/nexus/ghost_*` | Real telemetry / Not connected | C engine telemetry when running. Offline state otherwise. |
| Level 4 Sim Lab | `/sim_lab` | `/api/nexus/telemetry`, `/api/nexus/start` | Real telemetry / Not connected | No auto-start. Offline state when engine is idle. |
| Institutional Ops | `/ops` | `/api/ops/*`, `/api/nexus/telemetry`, `/api/sim/ledger_verify` | Real files / Telemetry | Flags and ledger verification are real. Unmeasured fields are labelled. |
| RL Execution | `/rl_lab` | `/api/rl/train` | Simulated | Ghost Exchange uses generated order flow; training returns `NOT_REQUIRED`. Labelled on page. |
| Alt Data | `/alt_data` | `/api/alt_data/feed` | Real RSS | Live headlines only. On-chain panel shows "Not connected". |
| Macro Desk | `/macro` | `/api/macro/state` | Real FRED | Shows cached/not-connected state with source and observation dates. |
| Time Machine | `/time_machine` | `/api/time_machine/run`, `/api/time_machine/report` | Historical replay | Cached BTC-USD or SPY path. Generated shock overlay is labelled synthetic. |
| CIO War Room | `/cio` | `/api/cio/metrics` | Measured ledger | Unmeasured fields (`capital_protected`, `execution_alpha_bps`, `sharpe_30d`) are null. |
| Day Trading Desk | `/day_trading` | `/api/day_trading/*`, `/api/intraday/backtest/{symbol}` | Real / Simulated fallback | Synthetic bars carry a "SYNTHETIC DATA" badge when provider fails. |

## Endpoints

| Endpoint | Method | Data class | Notes |
|---|---|---|---|
| `/api/overview` | GET | Real / Cached | Symbol count, latest prices, system status. |
| `/api/symbols` | GET | Real | Universe from `data/csv/equities/`. |
| `/api/symbols` | POST | Control | Adds symbol, fetches data. |
| `/api/symbols/{symbol}` | DELETE | Control | Removes symbol. |
| `/api/trend/{symbol}` | GET | Real / Cached | Price history, indicators, signals. |
| `/api/signals` | GET | Real / Cached | Recent trend signals. |
| `/api/performance` | GET | Measured ledger | Trades, positions, net P&L (cost basis), avg slippage. |
| `/api/predictions/screener` | GET | Model / Cached | Screens cached symbols. |
| `/api/predictions/{symbol}` | GET | Model / Cached | Forecast for one symbol. |
| `/api/predictions/advanced/{symbol}` | GET | Model / Cached | OU, momentum, Monte Carlo cones. |
| `/api/predictions/review/{symbol}` | GET | Real | Backtest of past forecasts vs outcomes. |
| `/api/backtest/run` | POST | Real / Cached | Backtest with costs on local data. |
| `/api/risk/gauntlet` | POST | Model + Real | Deflated Sharpe, Time Machine, friction tests. |
| `/api/research/hrp` | POST | Model over Cached | Hierarchical risk parity. |
| `/api/research/validation` | POST | Model over Cached | Validation statistics. |
| `/api/alpha/scan` | POST | Cached | Lead-lag scan on cached symbols. |
| `/api/alpha/signals` | GET | Cached | Saved signal file or empty list. |
| `/api/execution/simulate` | POST | Model over Cached | Execution algo simulation. |
| `/api/paper/state` | GET | Measured ledger | Account and recent trades. |
| `/api/paper/order` | POST | Measured ledger | Paper fill with risk gate and mark price. |
| `/api/paper/reset` | POST | Control | Resets paper account. |
| `/api/paper/autopilot/engage` | POST | Control | Writes flag file. |
| `/api/paper/autopilot/disengage` | POST | Control | Removes flag file. |
| `/api/paper/autopilot/status` | GET | Real | Reads flag file. |
| `/api/alpaca/config` | POST | Not connected | Returns 503; Alpaca is not configured. |
| `/api/alpaca/status` | GET | Not connected | Reports `configured:false`. |
| `/api/alpaca/order` | POST | Not connected | Returns 503; Alpaca is not configured. |
| `/api/cio/metrics` | GET | Measured ledger | Nulls for unmeasured fields. |
| `/api/ops/kill_switch` | POST | Control | Sets halt flag. |
| `/api/ops/reset` | POST | Control | Clears halt flag. |
| `/api/ops/start_surveillance` | POST | Control | Starts surveillance process. |
| `/api/sim/ledger_verify` | GET | Real | Verifies audit hash chain. |
| `/api/nexus/telemetry` | GET | Real telemetry | Stale/offline state when engine is not live. |
| `/api/nexus/start` | POST | Control | Starts Nexus engine. |
| `/api/nexus/logs` | GET | Real | Engine log file. |
| `/api/nexus/ghost_execute` | POST | Control | Writes stress-test trigger. |
| `/api/nexus/ghost_status` | GET | Real | Ghost exchange state from engine. |
| `/api/day_trading/analyze/{symbol}` | GET | Real / Simulated fallback | Marks synthetic bars. |
| `/api/day_trading/scalp` | GET | Real / Simulated fallback | Scalp setups. |
| `/api/day_trading/alerts` | GET | Real / Simulated fallback | Alert list. |
| `/api/intraday/backtest/{symbol}` | POST | Model over data | Intraday backtest. |
| `/api/rl/train` | POST | Not required | Returns `NOT_REQUIRED`; the C policy is a heuristic. |
| `/api/hivemind/start_daemon` | POST | Control | Starts daemon. |
| `/api/hivemind/status` | GET | Cached / Not connected | Reads daemon output file. |
| `/api/hivemind/logs` | GET | Real | Daemon log file or waiting message. |
| `/api/statarb/status` | GET | Cached / Not connected | Reads statarb output file. |
| `/api/time_machine/run` | POST | Historical replay | Cached benchmark path; strategy mode uses generated shock. |
| `/api/time_machine/report` | GET | Cached / IDLE | Last report or IDLE. |
| `/api/macro/state` | GET | Real FRED | `OK`, `CACHED`, or `NOT_CONNECTED`. |
| `/api/alt_data/feed` | GET | Real RSS | Headlines with C lexicon score; empty when unreachable. |
| `/api/vol/surface` | GET | Model | Black-Scholes surface with labelled synthetic smile. |
| `/api/vol/chain` | GET | Model | Black-Scholes option chain from inputs. |
| `/api/mlops/health` | GET | Not measured | `NO_DATA` until real evaluations are stored. |
| `/api/seed/force` | POST | Control | Refreshes seed status; no network fetch in offline builds. |
| `/api/seed/status` | GET | Real | Cache freshness metadata. |
| `/api/tape` | GET | Real | Fill/telemetry tape polled every 2 s (replaces `/ws/tape`). |

## Follow-up round (done)

- Execution Algos: "Model Savings vs Market Order" now compares the selected algo with a
  single-slice market order from the same Almgren-Chriss model. Shows `model_note`.
- Volatility Desk: displays `model_note` from `/api/vol/surface` and labels the chain.
- Nav: removed `LIVE`, `PRO`, `NEW`, `EXP`, and `C++20` badges and the fixed green status dot.
- Lab group: Nexus Engine, RL Execution, Level 4 Sim, Alpha Decay, and Time Machine moved
  into one "Lab" group.
- Polling: pages that are not live now poll every 5-10 seconds (was 1-3 seconds).
- Header: shows market data last refresh time and age from `/api/seed/status`.
- Paths: relative `data/...` paths resolve from the repo root or
  `QUANTCORE_DATA_DIR`.
