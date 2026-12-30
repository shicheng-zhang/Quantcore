# Roadmap

## Version 1.2.1 — Current Stable Release
- Unified C11 server, engine, API, and CLI in one binary (`build/quantcore`);
  the browser UI stays static HTML, CSS, and JS.
- SQLite storage replaces DuckDB (`paper_broker.db`, tick store); daily CSVs in
  `data/csv/equities/` replace runtime parquet reads; online fetch builds only
  with libcurl (`QC_HAVE_CURL`).
- Nexus C engine: SPSC queue, price-keyed limit order book, GhostExchange,
  institutional SOR, heuristic RL policy, audit hash chain with restart resume.
- Session-aware risk engine, Almgren-Chriss slippage, paper broker, CIO metrics.
- Static dashboard pages with command palette, keyboard hotkeys, density modes,
  and 2 s tape polling instead of a WebSocket.

## Version 1.3
- Small C YAML subset parser for a config file (decision D6); the legacy
  `config/system.yaml` is in the backup folder.
- Real L2 order-book depth for the Nexus engine (currently synthetic Poisson
  flow).
- CSRF and token hardening for control-plane POST endpoints.
- Optional real PPO policy tool outside the runtime (default stays the C
  heuristic policy).
- Expanded C API route tests and browser checks, including mobile layout.
- Continuous latency profiling and NUMA core affinity binding.

## Future
- Additional data providers and asset classes (fixed income, FX futures).
- Deeper broker integrations (Interactive Brokers, paper-first).
- Infrastructure and observability improvements.
