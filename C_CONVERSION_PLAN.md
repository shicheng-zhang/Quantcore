# QuantCore C Consolidation Plan

Goal: one server-side language, C. The browser side stays HTML, CSS, and JS.
The C++ engines, the Python research layer, and the Python web backend are
replaced by one C codebase. The old code stays in place until each C module
passes the ported tests, then it is deleted.

## Rules

1. Every server-side dependency is C, or exposes a C API only.
2. No FFI layer, no bindings, no embedded interpreter.
3. Each phase keeps the existing application runnable. Delete old code only
   after the C replacement passes its tests.
4. While Python still exists, use it as the reference answer for golden tests.
5. Fix known bugs while porting, do not copy them.

## End state

```
Makefile              one build: library + binary + launcher
include/quantcore/    core math, risk, research, broker, server headers
include/nexus/        engine headers (order book, sim, ledger, SOR)
src/                  C sources
tests/                C test programs (make test)
web/                  static browser UI
data/                 runtime data and daily CSV seed data
```

Build products: `libquantcore.a`, `quantcore` (server + engine modes + CLI),
`quantcore-tests`. One CI job builds and runs the C tests.

## Dependencies (C only)

| Need | Library | Status on this machine |
|---|---|---|
| Storage | SQLite 3 (`sqlite3.h`, pure C) | installed |
| Hashing / TLS | OpenSSL (`openssl/evp.h`, C API) | installed |
| Threads | POSIX `pthread` (C11 `threads.h` is optional) | installed |
| Math | libm | installed |
| HTTP client | libcurl (needs `apt-get install libcurl4-openssl-dev`) | **not installed** |
| JSON | small C parser (vendor cJSON, C, MIT) or hand-written | to add |
| HTTP server | hand-written HTTP/1.1 server over POSIX sockets | to write |
| WebSocket | defer; poll every 1-2 s from JS. Optional libwebsockets later | to decide |

Removed: pybind11, DuckDB, spdlog, nlohmann/json, ixwebsocket, Python runtime,
pip dependencies, CMake FetchContent downloads.

## What replaces what

| Today | In C | Phase |
|---|---|---|
| `cpp/src/feature_engine.cpp` | `src/feature_engine.c` | 2 (started) |
| `cpp/src/risk_engine.cpp` | `src/risk_engine.c` (plus fix loss-streak wiring) | 2 (started) |
| `cpp/src/data_engine.cpp` (DuckDB views) | SQLite + query helpers | 3 |
| `cpp/src/bindings.cpp` | deleted, no bindings needed | 9 |
| `python/quantcore/research/validation.py` | `src/validation.c` | 2 (started) |
| `python/quantcore/vol/black_scholes.py` | `src/black_scholes.c` | 2 (started) |
| `python/quantcore/portfolio/hrp.py` | `src/portfolio.c` | 2 |
| `python/quantcore/research/backtester.py` | `src/backtester.c` | 2 |
| `python/quantcore/research/stat_arb.py` | `src/stat_arb.c` | 2 |
| `python/quantcore/research/alpha_hunter.py` | `src/alpha_hunter.c` | 2 |
| `python/quantcore/research/prediction_suite.py` | `src/prediction.c` (split in two files) | 2 |
| `python/quantcore/risk/gauntlet.py` | `src/gauntlet.c` | 7 |
| `python/quantcore/data/provider.py` | `src/provider.c` (libcurl, Stooq CSV + Yahoo JSON) | 3 |
| `python/quantcore/data/tick_store.py` | `src/tick_store.c` (SQLite) | 3 |
| `python/quantcore/data/seed_guard.py` | `src/seed_guard.c` | 3 |
| `python/quantcore/broker/paper_ledger.py` | `src/ledger.c` (SQLite, same tables) | 3 |
| `python/quantcore/broker/paper_broker.py` | `src/broker.c` (SQLite + risk gate + slippage) | 5 |
| `python/quantcore/execution/algos.py` | `src/exec_algos.c` (one shared slippage module) | 5 |
| `nexus/include/limit_order_book.h` | `src/order_book.c` | 4 (started) |
| `nexus/include/spsc_queue.h` | `src/spsc_queue.c` (pthread mutex producer) | 4 |
| `nexus/include/audit_ledger.h` | `src/audit_ledger.c` (+ fix restart chain bug) | 4 |
| `nexus/include/microstructure_sim.h` | `src/microstructure.c` | 4 |
| `nexus/include/ghost_exchange.h` | `src/ghost_exchange.c` | 4 |
| `nexus/include/institutional_ops.h` | `src/institutional_ops.c` | 4 |
| `nexus/include/rl_policy.h` | `src/rl_policy.c` | 4 |
| `nexus/src/main.cpp` | `src/engine_main.c` | 4 |
| `python/quantcore/day_trading/*.py` | `src/day_trading.c` | 7 |
| `python/quantcore/macro/fred_macro.py` | `src/macro.c` (libcurl + cache file) | 7 |
| `python/quantcore/alt_data/satellite.py` | `src/satellite.c` (libcurl RSS + simple lexicon) | 7 |
| `python/quantcore/nlp/*` | C lexicon scorer (VADER port or simpler) | 7 |
| `python/quantcore/mlops/decay_monitor.py` | `src/decay.c` | 7 |
| `python/quantcore/hivemind/quant_daemon.py` | `src/hivemind.c` + shared `HiveMindState` header | 4 |
| `python/quantcore/replay/time_machine.py` | `src/time_machine.c` | 7 |
| `python/quantcore/rl/*.py` | heuristic policy only; live PPO training dropped (decision D1) | 4 |
| `python/quantcore/cio/*.py` | `src/cio.c` | 5 |
| `web/backend/*.py` (FastAPI, 7 routers, ~59 routes) | `src/http_server.c` + `routes_*.c` | 6 |
| `web/templates/*.html` (Jinja2) | static HTML + JS `fetch()` (drop Jinja) | 8 |
| `web/static/js/*`, `style.css` | kept, adapted to the C API | 8 |
| `python/scripts/supervisor.py` | `quantcore supervisor` subcommand | 6 |
| `infra_tui.py` (textual) | small ncurses menu, or drop | 8 |
| `setup.sh`, `run_web.sh`, `start_firm.sh` | Makefile + one `quantcore` binary | 9 |

## Decisions needed (defaults chosen)

- **D1 — RL:** keep the C heuristic execution policy. Drop Python PPO training.
  No Python helper in the runtime. If real PPO is wanted later, it is a
  separate optional tool, not part of the stack.
- **D2 — Storage:** SQLite replaces DuckDB everywhere. Convert the shipped
  stock parquet (14 files, 6.2 MB) to CSV once; runtime reads CSV or SQLite.
- **D3 — Web UI:** static HTML plus JS `fetch()` JSON from the C server. No
  server-side template engine. Keep the current CSS/JS design and pages.
- **D4 — Real-time:** replace the WebSocket tape with JS polling (1-2 s) first.
  Add WebSocket only if it is needed.
- **D5 — Sentiment:** simple C lexicon scorer. VADER import is dropped.
- **D6 — Config:** small hand-written YAML subset parser for `config/system.yaml`
  (only flat sections and scalars are used), env overrides kept.
- **D7 — TUI:** keep a minimal ncurses menu or drop it. Default: drop; the web
  UI covers it.

## Phases

### Phase 0 — Plan and freeze (this change)
- Tag current release as the reference. Write this plan.
- Do not edit old code except for tests.

### Phase 1 — C foundation (started)
- `src/`, `include/`, and `tests/` trees, `Makefile` (`make`, `make test`, `make clean`).
- `include/quantcore/types.h`: fixed-size structs shared by all modules.
- Test harness in plain C (`CHECK`, `CHECK_NEAR`).
- CI job `c-tests`: build library and run tests on every push.

### Phase 2 — Core math library
- Port in this order: feature engine, risk engine, validation (DSR, decay),
  Black-Scholes, HRP, backtester, StatArb, alpha hunter, prediction suite.
- Port each existing test. Add golden comparisons against the Python outputs
  before Python is removed.
- Exit: every core function has a passing C test; no C++ or Python needed to
  build `libquantcore.a`.

### Phase 3 — Data layer
- `provider.c`: libcurl fetch, yfinance-style Yahoo JSON first, Stooq CSV
  fallback, 60 s in-memory TTL cache, file cache. Requires libcurl headers
  installed (`apt-get install -y libcurl4-openssl-dev`).
- `ledger.c`: SQLite tables `account`, `positions`, `trades` (same columns as
  the DuckDB ledger). One writer lock.
- `tick_store.c`: SQLite tables `ticks`, `bars_1m`, `tod_volume`; 1m to
  5m/15m aggregation; volume profile.
- One-time conversion: parquet to CSV (one-time Python tool `parquet_to_csv.py` run once
  while Python exists, or use pandas in a dev venv).
- `seed_guard.c`: freshness check, boot counter, background refresh thread.
- Exit: paper data and price history load and query with SQLite only.

### Phase 4 — Nexus engine in C
- Order book (started, sorted arrays, max 1024 levels per side).
- SPSC queue (mutex-serialized producer, single lock-free consumer).
- Audit ledger (OpenSSL SHA-256, 64-bit truncation, `flock`, rotation). Fix the
  restart bug: on open, read the last record and resume `prev_hash` and `seq`.
- Microstructure sim, GhostExchange, InstitutionalOps SOR, kill switch,
  HiveMind mmap struct (605 bytes, one header checked at compile time).
- Engine main: pthreads for feed, consumer, telemetry, ghost, micro generator.
  Replace ixwebsocket with a C feed client (libcurl or libwebsockets).
  Telemetry writes JSON atomically (temp file + rename).
- Exit: `quantcore engine` runs standalone and writes telemetry + ledger.

### Phase 5 — Broker, execution, ops
- `broker.c`: paper orders through the C risk gate, unified slippage module
  used by broker, exec algos, and engine. Fix the loss-streak bug: call
  `record_trade_result` with the realized win/loss on every closing fill.
- Mark price rule: reject if no live/cached price; include price age and
  source in the fill record.
- `cio.c`: realized P*L from the ledger, nulls for unmeasured fields.
- Exit: paper trading works end to end from a C test and a CLI command.

### Phase 6 — HTTP server and API
- `http_server.c`: POSIX sockets, HTTP/1.1, request parser with body limits,
  route table, static file serving with MIME types and path traversal guard.
- Security guard port: loopback check, forwarding-header check, origin check,
  constant-time token compare.
- Port the 59 routes from the 7 routers. Keep degraded responses (200/503 with
  `error`) instead of crashes.
- `supervisor` subcommand owns child PIDs (web, engine, optional daemons).
- Exit: dashboard loads from the C server; `curl` smoke tests cover the routes.

### Phase 7 — Research extras and day trading
- Day trading engine and signals (VWAP, RSI Wilder, ORB, RVOL, gap, delta).
- Macro FRED (libcurl + JSON cache), satellite RSS, decay monitor, time
  machine, risk gauntlet, hivemind daemon, prediction suite if not done in 2.
- Exit: every remaining `/api/*` route has a C implementation and a test.

### Phase 8 — Web UI cutover
- Convert Jinja templates to static HTML. Replace template variables with a
  small JS boot (version, nav state).
- Point `app.js`, `console.js`, page scripts at the C server.
- Replace WebSocket tape with polling.
- Exit: no template engine; `web/templates` are plain HTML.

### Phase 9 — Cutover and cleanup
- Delete `cpp/`, `nexus/`, `build`, `nexus/build`, `python/`, `.venv`,
  `requirements*.txt`, `pyproject.toml`, CMake files, Python tests/scripts.
- Update README, ARCHITECTURE, DEVELOPER_GUIDE, CONFIGURATION, DATA_AUDIT.
- CI: one job, `make test`; optional release job builds `quantcore`.
- Exit: one language, one build, one binary; docs describe only C.

## C API conventions

- Prefix `qc_` for core, `nexus_` for engine. Types end in `_t`.
- Caller owns output buffers; functions never malloc unless documented.
- No hidden globals except the documented in-memory provider cache.
- Out-buffer functions return count or 0/-1 on error; document NaN behavior.
- Strings are fixed `char[QC_MAX_SYMBOL]` (16 bytes) in structs.
- Errors: return code + reason string where the API has a reason.
- All timestamps are UTC epoch nanoseconds (`int64_t`) unless noted.

## Test strategy

- Keep `pytest` running until Phase 9. It is the safety net and reference.
- Every ported module has a C test with the same cases as the old test.
- Golden values: record Python outputs for sample inputs in C test literals
  before deleting the Python code.
- `make test` must pass at every commit.
- Add HTTP smoke tests (shell + curl) in Phase 6.
- CI runs `pytest` and `make test` during the transition.

## Risks and mitigations

| Risk | Mitigation |
|---|---|
| Port drifts from old behavior | Port tests first, compare numeric outputs |
| Big-bang rewrite breaks UI | Old stack stays until Phase 9; cut over per route |
| Data conversion loss | Keep original parquet untouched; verify row and price counts |
| libcurl absent on build machine | Document package name; keep seed data usable offline |
| Loss of research flexibility | Accepted; decide new work in C |
| C string/memory bugs | Small fixed structs, `-Wall -Wextra -Wpedantic`, tests |
| RL training loss | Documented in README; heuristic policy stays |

## Progress log

- 2026-12-29 — Phase 0 plan written. Phase 1 started (`src/` and `include/` trees, Makefile,
  types). Phase 2 started: feature engine, risk engine, validation,
  Black-Scholes. Phase 4 started: limit order book. All ported tests green.
- 2026-12-29 (cont.) — Phase 2: backtester, HRP, StatArb, alpha hunter ported
  with golden values from Python. Phase 4: audit ledger ported with the
  restart-chain fix and the file verifier. 3 test programs, 379 assertions,
  0 warnings. `make test` green.
- 2026-12-29 (cont.) — Phases 3–5: SQLite paper ledger and tick store, parquet
  converted once to `data/csv/equities/*.csv`, seed guard, provider cache,
  prediction suite, SPSC queue, order book, microstructure sim, ghost exchange,
  SOR, RL heuristic policy, engine main, HiveMind mmap. Broker + unified
  slippage + execution algos + CIO metrics ported; fixed HRP positional weight
  relabeling, audit-ledger restart resume, paper-ledger short average cost, and
  broker loss-streak wiring.
- 2026-12-29 (cont.) — Phase 6: hand-written HTTP/1.1 server over POSIX sockets
  with route table, query/body parsing, 1 MB body cap, static serving with MIME
  table and traversal guard; security guard (same-origin, loopback only without
  forwarding headers, constant-time `QUANTCORE_CONTROL_TOKEN`); all API routes
  ported (extra `/api/tape` polling endpoint replaces `/ws/tape`); process
  supervisor and CLI (`serve`, `engine`, `hivemind`, `surveil`, `supervisor`,
  `ledger-verify`, `paper`). All responses stay degraded JSON instead of 500.
  Fixed provider CSV truncation to keep the most recent rows, route matching
  for `{param}` segments, and prompt server shutdown via poll timeout.
- 2026-12-29 (cont.) — Phase 7: macro classifier + FRED cache, C lexicon
  sentiment (decision D5), satellite feed store, time machine, risk gauntlet,
  alpha decay health, day-trading RSI/ATR/ORB JSON with full minute timestamps,
  stat-arb/HiveMind daemon, seed guard, security policy. Added
  `tests/test_phase7.c` (233 checks) and `tests/test_http.c` (39 checks).
- 2026-12-29 (cont.) — Phase 8: one-time tool `flatten_templates.py` generated 22
  static HTML pages under `web/static/pages/` from the Jinja templates (no
  template engine remains in the C path); `console.js` polls `/api/tape` every
  2 s instead of opening a WebSocket. Pages load and all route smoke tests pass
  against `./build/quantcore serve`.
- 2026-12-29 (cont.) — Phase 9: CI reduced to one C job (`make test` with
  libssl-dev and libsqlite3-dev); README and this plan updated. Old Python/C++
  code is kept in the tree (uncommitted local work and reference tests) and is
  no longer required to run the C server; deletion of the old stack is left as
  an explicit cleanup step.
- 2026-12-29 (cont.) — Docs and stability pass: README, ARCHITECTURE,
  DEVELOPER_GUIDE, CONFIGURATION, USER_GUIDE, TROUBLESHOOTING, STABILITY_PLAN,
  CONTRIBUTING, ROADMAP, DATA_AUDIT, and RELEASES updated to the C stack;
  `scripts/verify_stability.sh` now runs a clean C build, `make test`, and
  `git diff --check`; user-facing HTML copy no longer says Python/C++/VADER/
  DuckDB; Trends period/interval toggles and chart window fixed.

## Current state of the C tree

Complete C11 server, engine, API, and tests. `make` builds
`build/libquantcore.a` and `build/quantcore` with zero warnings. `make
test` runs 9 test programs: 10,234 checks, 0 failures.

- Build and dependencies: SQLite 3, OpenSSL, pthread, libm. libcurl is optional:
  online provider/RSS/FRED code builds only with `QC_HAVE_CURL`; offline paths
  (local CSV cache, cached JSON, empty feeds) always build.
- Storage: SQLite replaces DuckDB (`paper_broker.db`, tick store); daily CSVs
  in `data/csv/equities/` replace runtime parquet reads.
- Core/research: `feature_engine`, `risk_engine`, `validation`, `black_scholes`,
  `backtester`, `portfolio` (HRP fixed), `stat_arb`, `alpha_hunter`,
  `prediction`, `slippage`, `exec_algos`, `broker`, `cio`.
- Engine: `order_book`, `spsc_queue`, `microstructure`, `ghost_exchange`,
  `institutional_ops`, `rl_policy` (heuristic only; D1), `audit_ledger` (restart
  chain fixed), `hivemind` (605-byte packed state), `engine_main`.
- Server/API: `http_server`, `json`, `security`, `api.c` + `api_extra.c`
  (all routes), `supervisor`, `pages.c` serving `web/static/pages/*.html`.
- Research extras: `day_trading` (Wilder RSI/ATR, ORB), `macro` (FRED cache),
  `alt_data` (lexicon sentiment + 50-item satellite feed), `time_machine`
  (replay, gauntlet, decay), `hivemind_daemon`, `seed_guard`, `market_data`.
- UI: static HTML/CSS/JS pages generated by one-time tool `flatten_templates.py`;
  `console.js` polls `/api/tape` every 2 s; no WebSocket or template engine.
- Tests: `test_core`, `test_data`, `test_engine`, `test_ledger`,
  `test_prediction`, `test_research`, `test_broker`, `test_http`, `test_phase7`.
- CLI: `quantcore serve [--host H] [--port N] [--data DIR] [--web DIR]`,
  `engine`, `hivemind`, `surveil`, `supervisor start|stop|status <service>`,
  `ledger-verify <path>`, `paper state|reset|order ...`, `version`.

Known differences from the old stack: RL training endpoint returns
`NOT_REQUIRED` (heuristic policy); C RNG differs from numpy for synthetic
intraday bars; sentiment uses a C lexicon, not VADER; YAML subset parser (D6)
is not implemented, so config defaults are used; Alpaca endpoints return
`degraded`/`configured:false` offline.

The legacy `python/`, `cpp/`, and `nexus/` trees, `web/backend/`,
`web/templates/`, `web/static/data/`, `tests/`, root Python/shell scripts,
old build trees (`.venv/`, `build/`, `nexus/build/`), old data (`data/raw/`,
`data/analytics.db`, `data/paper_broker.duckdb`, `data/models/`), `data_cache/`,
`screenshots/`, `config/system.yaml`, and the one-time Python conversion tools
(in `../Quantcore-backup/legacy-files-2026-12-29/c/tools/`) are moved out of the repository to
`../Quantcore-backup/legacy-files-2026-12-29/`. They are not built or used by
the C server.
