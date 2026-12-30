# Troubleshooting

Known issues and fixes for the C stack.

## Build fails

Install the C toolchain and headers, then rebuild cleanly:

```bash
sudo apt-get install -y build-essential libssl-dev libsqlite3-dev
make clean && make
```

The build needs GCC or Clang with C11 support. Online feeds also need
`libcurl4-openssl-dev` and `-DQC_HAVE_CURL`.

## Server does not start or port is in use

Check for another process on the port and pick a free one:

```bash
./build/quantcore serve --host 127.0.0.1 --port 8099
curl http://127.0.0.1:8099/api/health
```

A healthy server returns `{"status":"ok","backend":"c"}`.
Run from the repository root so `data/` and `web/` resolve.

## Charts are empty or a symbol is rejected

Charts need a CSV at `data/csv/equities/<SYMBOL>.csv` with the header
`Date,Open,High,Low,Close,Volume`. Check `/api/symbols` for the loaded list.
The server reads the daily CSV cache first; online fetch is optional and
needs libcurl (`QC_HAVE_CURL`).

## Trends period or interval toggles look wrong

The Trends API accepts `period` (`1d`, `5d`, `7d`, `1mo`, `2mo`, `3mo`,
`6mo`, `ytd`, `1y`, `2y`, `5y`, `10y`, `max`) and `interval` (`1d`, `1wk`).
Other intervals fall back to daily bars and report `data_interval: "1d"`.
The `Max` period loads up to 6,000 daily bars, so it starts at 2003 for AMD,
not at the first trading day in the CSV (1980). This is a known cap.

## Online feeds are degraded

Macro shows `NOT_CONNECTED`, satellite headlines are empty, and Stooq/Yahoo
fetches fail when libcurl headers are absent or the network is unreachable.
This is expected offline behavior. Cached JSON is used when present.

## Paper orders reject with RISK_REJECT

The risk gate blocks new positions after 15:55 ET ("Flat deadline: no new
positions after 15:55 ET"), after the daily loss limit, after 5 consecutive
losses, or over the position concentration limit. Orders also reject with
`NO_MARKET_PRICE` when no mark price exists. These checks are by design.

## Alpaca endpoints return configured:false

The C server does not read Alpaca credentials. `/api/alpaca/status` reports
`configured:false`, and `/api/alpaca/order` and `/api/alpaca/config` return
503. Paper trading uses the local SQLite broker.

## Audit chip shows "AUDIT — No ledger entries yet"

The footer audit chip verifies the Nexus audit chain in
`data/audit_ledger.bin`. With no engine run, there is no ledger yet and the
chip stays neutral. Run the engine or verify a file with
`./build/quantcore ledger-verify <path>`.

## Supervisor status looks stale

The supervisor stores PIDs in `data/runtime/supervisor.json`. Check with:

```bash
./build/quantcore supervisor status nexus
./build/quantcore supervisor status hivemind
```

If a process was killed outside the supervisor, start or stop it again to
refresh the state.

## Legacy stack instructions do not apply

Do not run `setup.sh`, `run_web.sh`, `start_firm.sh`, `infra_tui.py`,
`pytest`, or `pip install`. Those files belong to the old Python/C++ stack
and are kept for reference only.
