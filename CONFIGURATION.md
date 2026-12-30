# Configuration

The C server uses built-in defaults. The legacy `config/system.yaml` is in
the backup folder (`../Quantcore-backup/legacy-files-2026-12-29/config/`) and is not read by
the C server (the YAML subset parser is not implemented). No environment
override changes the risk defaults.

## Environment variables

| Variable | Purpose |
|---|---|
| `QUANTCORE_DATA_DIR` | Data directory (default: `data` from the repository root) |
| `QUANTCORE_ROOT` | Project root for supervisor child processes and paths |
| `QUANTCORE_CONTROL_TOKEN` | Token for remote access to control endpoints (`X-QuantCore-Token` header) |
| `QUANTCORE_DARK_PCT` | Dark-pool share for the Nexus SOR (`0.0`–`1.0`, default `0.30`) |

Alpaca paper credentials (`APCA_API_KEY_ID`, `APCA_API_SECRET_KEY`) are not
read by the C server. Alpaca endpoints return `configured: false` and a 503
for order/config requests.

## Risk defaults

These values are compiled into `src/broker.c` and `src/risk_engine.c`:

| Limit | Default |
|---|---|
| `max_position_pct` (post-trade concentration) | `0.05` |
| `max_daily_loss_pct` | `0.03` |
| `max_intraday_loss_pct` | `0.02` |
| `max_drawdown_pct` | `0.10` |
| `max_trades_per_day` | `50` |
| `max_consecutive_losses` | `5` |
| `max_position_hold_minutes` | `120` |
| Session | `09:30`–`16:00` ET |
| Flat deadline | `15:55` ET |

## Runtime artifacts

Runtime state (logs, supervisor state, caches, SQLite databases) belongs under
`data/` and is never a source input. Shipped seed data is
`data/csv/equities/*.csv`; runtime databases are `data/paper_broker.db` and
the tick store. JSON caches, reports, and the audit ledger also live under
`data/`.

## Control-plane security

The dashboard is intended to run on loopback. Control endpoints (trading and
process state) require a same-origin request, and either a loopback client
(without forwarding headers) or a valid `QUANTCORE_CONTROL_TOKEN` sent in the
`x-quantcore-token` header. Do not bind the server to a public interface
without setting the token.
