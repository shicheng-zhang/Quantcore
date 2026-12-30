# Developer Guide

## Repository layout

```
Makefile              one build: library + binary + launcher
include/quantcore/    core math, risk, research, broker, server headers
include/nexus/        engine headers (order book, sim, ledger, SOR)
src/                  C sources
tests/                C test programs (make test)
web/
  static/pages/         served static HTML pages (22 pages)
  static/js/            app.js, console.js, console-init.js, vendored libs
  static/css/           style.css
data/
  csv/equities/         shipped daily CSV seed data (14 symbols)
  paper_broker.db       SQLite paper ledger and tick store (runtime)
  runtime/              supervisor state and logs (runtime)
```

The old stack and the one-time conversion tools are out of the repository,
in `../Quantcore-backup/legacy-files-2026-12-29/`.

## Build

Dependencies: a C11 compiler, `make`, OpenSSL, SQLite 3, pthread, and libm.
libcurl headers are optional; online feeds build only with `QC_HAVE_CURL`.

```bash
sudo apt-get install -y build-essential libssl-dev libsqlite3-dev
make                 # builds build/libquantcore.a, build/quantcore, build/quantcore-run
./build/quantcore-run   # starts the server on a free port and opens the browser
```

Optional online feeds:

```bash
sudo apt-get install -y libcurl4-openssl-dev
make CFLAGS="-std=c11 -O2 -Wall -Wextra -Wpedantic -DQC_HAVE_CURL"
```

## Adding a market symbol

Put a daily CSV at `data/csv/equities/<SYMBOL>.csv` with the header
`Date,Open,High,Low,Close,Volume`. The symbol list is read from that directory.
There is no online fetch in the default offline build.

## Adding an API endpoint

1. Add the handler in `src/api.c` or `src/api_extra.c` (declare it in
   `src/api_common.h` if it lives in `api_extra.c`).
2. Call `qc_api_control(req, res)` in any handler that changes trading or
   process state.
3. Register the route in `qc_api_routes[]` in `src/api.c`.
4. Add tests under `tests/test_*.c` and run `make test`.

## Adding a dashboard page

1. Create `web/static/pages/<page>.html` (copy a page for the shared layout).
2. Add a page handler in `src/pages.c` and register the route in
   `qc_api_routes[]`.
3. Add a nav link in the sidebar HTML.
4. Rebuild with `make`.

## Testing

```bash
make test
```

The C test suite has 9 programs and 10,234 checks.

Full stability gate (clean build, tests, whitespace check):

```bash
bash scripts/verify_stability.sh
```

## Conventions

- Server-side code is C11 only. Do not add a runtime in another language.
- Browser code is HTML, CSS, and JS only. No template engine.
- Prefix `qc_` for core and `nexus_` for engine symbols. Types end in `_t`.
- Keep `-Wall -Wextra -Wpedantic` clean.
- Keep data honesty: label simulated data, and do not call a heuristic a
  learned model.
