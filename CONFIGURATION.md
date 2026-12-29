# Configuration

Primary configuration lives in `config/system.yaml`. It is validated at load time by Pydantic; invalid values (e.g., a risk limit above 1.0) are rejected.

## system.yaml

```yaml
config_version: 1            # bump when the schema changes
system:
  database_path: "data/analytics.db"
  runtime_dir: "data/runtime"
data:
  prefer_live_data: true      # true = pull live provider data before cache
  parquet_views:
    market_data: "data/raw/equities/"
risk:
  max_position_pct: 0.05          # post-trade concentration (was single-order notional)
  max_daily_loss_pct: 0.03
  max_intraday_loss_pct: 0.02     # session loss from 09:30 ET open (day-trading, NEW)
  max_drawdown_pct: 0.10
  max_trades_per_day: 50          # throttle overtrading (NEW)
  max_consecutive_losses: 5       # halt after N losers (NEW)
  max_position_hold_minutes: 120  # force flat after 2h (day-trading, NEW)
  session_start: "09:30"          # ET, for RiskEngine flat_deadline 15:55 (NEW)
  flat_deadline: "15:55"
```

## Environment variables

Environment overrides are explicit and never mutate the YAML file.

| Variable | Purpose |
|---|---|
| `QUANTCORE_PREFER_LIVE_DATA` | `false` to read the local cache before the live provider (default: live first) |
| `QUANTCORE_AUTO_RESEED` | `false` to disable the boot/periodic price refresh (default: enabled) |
| `QUANTCORE_REFRESH_INTERVAL` | Seconds between background price pulls (default: 300) |
| `QUANTCORE_CONTROL_TOKEN` | Token for remote access to control endpoints |
| `QUANTCORE_RUNTIME_DIR` | Override the runtime artifact directory |
| `APCA_API_KEY_ID` / `APCA_API_SECRET_KEY` | Alpaca paper API credentials (optional) |

## Runtime artifacts

Runtime state (logs, telemetry, supervisor state) belongs under `data/runtime/` and is never a source input. The persistent market cache lives in `data/raw/equities/`.

## Control-plane security

The dashboard is intended to run on loopback. Endpoints that mutate trading or process state require either a loopback client or a valid `QUANTCORE_CONTROL_TOKEN`. Do not bind Uvicorn to a public interface without setting the token.
