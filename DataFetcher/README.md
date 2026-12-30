# DataFetcher

Python tooling that fetches Databento and Yahoo Finance OHLCV history into an identity-separated DuckDB store and exports CSV snapshots. This module is the **only writer** to `StockData/MarketData.duckdb`. The database is a developer ingestion/verification store; the V1 release design builds an immutable snapshot from approved extracted CSV inputs. Yahoo data is developer-only and has unknown split-adjustment provenance. Native Yahoo hourly downloads cover the regular session; the local gap updater separately aggregates complete minute data to aligned UTC hours. Yahoo output is eligible only for explicitly warned local research snapshots and backtests; it is not cleared for redistribution.

For the system architecture, see [`Docs/Specs/`](../Docs/Specs/README.md) (in
particular [`DataLayer.md`](../Docs/Specs/DataLayer.md)).

---

## Data layout

| Path                          | Purpose                                                                           |
| ----------------------------- | --------------------------------------------------------------------------------- |
| `StockData/Symbols.txt`       | List of tickers to fetch or export                                                |
| `StockData/MarketData.duckdb` | DuckDB database (created when you collect)                                        |
| `StockData/Extracted/`        | CSV files produced by extraction (one file per symbol; the current reviewed snapshot is tracked) |
| `DataFetcher/`                | `FetchDatabento.py`, `FetchYahoo.py`, `GetFromDb.py`, shared store, and pinned Python requirements |

The fetch scripts locate the **project root** by walking upward from `DataFetcher/` until they find **`StockData/Symbols.txt`**, or use **`STOCK_REPO_ROOT`** (see below).

Bar interval for **Databento** must be a **native Databento schema** (`ohlcv-1s`, **`ohlcv-1m`**, **`ohlcv-1h`**, `ohlcv-1d`, `ohlcv-eod`; there is no **`ohlcv-30min`**). Configure its schema and time range via CLI flags or env vars (**`--schema-name` / `SCHEMA_NAME`**, **`--start-ts` / `START_TS`**, **`--end-ts` / `END_TS`**). The default end timestamp is fixed (see `DEFAULT_END_TS` in **`FetchDatabento.py`**); bump it or pass **`--end-ts`** to extend the window. For 30-minute bars, fetch finer data (e.g. `ohlcv-1m`) and resample in pandas. The DuckDB table **`hourlyBars`** keeps a legacy name; each stored row is keyed by symbol, UTC timestamp, provider, timeframe, session, and adjustment basis.

---

## Prerequisites (Python pipeline)

Create a virtual environment at the **repository root** (recommended):

```bash
python3 -m venv .venv
source .venv/bin/activate   # Windows: .venv\Scripts\activate
pip install -r DataFetcher/requirements.txt
```

## API key (Databento)

Export the key in the shell that runs the fetcher:

```bash
export DATABENTO_API_KEY='your-key-here'
```

The checked-in Python entry points do not load a `.env` file. Do not commit
credentials. Rotate the key immediately if it is exposed.

---

## Symbol list (`StockData/Symbols.txt`)

- One symbol per line.
- Blank lines and lines starting with `#` are ignored.
- Allowed characters per line: letters, digits, `._-` only (consistent with **`GetFromDb.py`** extraction).

Example:

```text
# US equities
AAPL
TSLA
```

## Collect data (API → DuckDB)

From the **repository root**:

```bash
python3 DataFetcher/FetchDatabento.py
```

Writes **`StockData/MarketData.duckdb`** and upserts rows for every symbol using the configured schema (default `ohlcv-1h`).

Optional:

```bash
python3 DataFetcher/FetchDatabento.py \
  --symbol-file path/to/other_symbols.txt \
  --db-path path/to/other.duckdb \
  --schema-name ohlcv-1m \
  --start-ts 2020-01-01T00:00:00Z \
  --end-ts 2024-12-31T23:59:59Z \
  --symbol-batch-size 25
```

**Large watchlists (e.g. S&P 500–sized):** Databento may return **`402 account_insufficient_funds`** when a request exceeds **prepaid / per-call** limits. The fetcher splits by **fewer symbols** first (stderr note). If **`402`** persists for **one symbol** across the full **`--start-ts` … `--end-ts`** window, it **bisects the clock range**, merges the pieces, and retries until slices fit—or until each slice is down to roughly **one hour** of calendar span (then warns once, skips that symbol, and continues; widen credits / use a coarser schema / narrow the window to recover it). Tune **`--symbol-batch-size`** / **`SYMBOL_BATCH_SIZE`** (default **50**; **`0`** batches every symbol in one call). **[Databento billing](https://databento.com/docs/portal/billing)**.

**Parallel batches (default):** **`--parallel-batches`** / **`PARALLEL_BATCHES`** (default **4**, **`1`** = serial) limits outstanding Databento fetches while DuckDB writes and their roundtrip checks remain single-threaded. The most recently written frame may also remain in memory for reporting. A write or validation failure stops new scheduling and drains running fetches. Lower this number if you start hitting **`429`** rate-limit errors; raise it only when your connection and Databento entitlements permit more concurrency.

**Re-running after a partial fetch:** The fetcher skips a symbol only when committed successful request intervals for the same schema cover the entire requested half-open window. Adjacent or overlapping intervals can cover it, including successful empty responses; endpoint bars alone do not prove completion. Legacy databases without interval records are fetched again. An incompatible existing table fails before a provider request. Use **`--force-full`** to re-request every symbol.

**Unknown or wrong tickers:** If Databento rejects a symbol (e.g. not on **`XNAS.ITCH`**, delisted, typo), the fetcher **bisects that batch**, prints **`Warning: skipping …`** to **stderr** for each bad symbol, and keeps loading the rest. Use **`--strict-symbols`** to fail fast on the first batch error instead.

**`422 data_end_after_available_end`:** your **`--end-ts`** / **`END_TS`** is past the dataset's **`available_end`**. Lower **`END_TS`** to the latest time Databento reports for **`XNAS.ITCH`** (see [datasets](https://databento.com/docs/api-reference-historical/basics/datasets)).

Before saving, fetched bars are validated: missing or non-finite values, non-positive prices, negative volume, and OHLC range violations (`high < max(open,close,low)` or `low > min(open,close,high)`) abort the batch. The upsert, row-count invariant and roundtrip comparison run in one DuckDB transaction; a failed check rolls back the batch.

---

## Collect Yahoo Finance hourly data

Yahoo is a separate historical acquisition path. It does not use a Databento key
or change the Databento fetch behavior. Pass a half-open UTC date range and use a
separate database for isolated research when desired:

```bash
python3 DataFetcher/FetchYahoo.py \
  --symbol-file path/to/symbols.txt \
  --db-path path/to/yahoo-research.duckdb \
  --start-ts 2025-01-02T00:00:00Z \
  --end-ts 2025-01-04T00:00:00Z
```

The fetcher requests `interval="1h"`, `prepost=False`, `auto_adjust=False`,
`back_adjust=False`, and `repair=False`. It stores Yahoo-returned OHLC, not
`Adj Close`, and converts timezone-aware Yahoo labels to UTC without shifting
the half-hour session labels. It rejects naive timestamps, non-regular-session
rows, invalid OHLCV values, and duplicate symbol/timestamp keys. It validates
the returned values, then rounds OHLC to nine decimal places and volume to six
to match the engine's fixed-point scale. The exclusive end timestamp is
honored. A symbol with no returned bars is reported and skipped. If every
symbol is empty, the command exits with status **2** and leaves DuckDB
unchanged. Request or validation errors stop the run.

Yahoo rows are stored as `(source=yahoo, schemaName=ohlcv-1h,
session=regular, adjustmentBasis=unknown)`. `auto_adjust=False` disables
yfinance's local automatic OHLC adjustment; it does not prove that Yahoo's
historical bars are unadjusted for splits. Historical Yahoo prices are generally
already split-adjusted, but exceptions are possible; the price basis of any
individual series and the volume basis are unverified. A live yfinance 1.8.0 probe around
NFLX's 10-for-1 split on 2025-11-17 returned hourly prices near $110 to $115 on
both sides of the event. That observation is consistent with Yahoo returning
pre-split bars on a split-adjusted basis for this case, but it is not a promise
for other symbols or dates. See the primary evidence and limits in
[`Docs/Specs/DataLayer.md`](../Docs/Specs/DataLayer.md#22-provider-and-bar-identity).

The explicit `yahooRegularSession` snapshot profile accepts these unknown-basis
exports for local research only, with a required hashed manifest warning and
persisted Result warning. Do not manually relabel exports as raw. The snapshot builder does not verify Yahoo's price adjustments
or certify split coverage. It applies no automatic split adjustment to prices,
volume, or holdings. Future splits may affect historical prices. Yahoo data
from this fetcher is therefore not corporate-action-safe for backtests. Yahoo
data is not cleared for redistribution or for the `StockData/Extracted`
release-snapshot input.

---

## Extract data (DuckDB → CSV)

Requires an existing **`StockData/MarketData.duckdb`** (run collect first unless you passed a custom **`--db-path`**):

```bash
python3 DataFetcher/GetFromDb.py
```

Reads **`StockData/Symbols.txt`** by default and writes one CSV per requested symbol under **`StockData/Extracted/`** (e.g. `AAPL.csv`; dots in tickers become underscores in filenames). Each default file contains the OHLCV columns (`symbol, ts, open, high, low, close, volume`) and timestamps are emitted in **UTC** so output is reproducible across machines. A staged generation includes `SourceManifest.btesource`, with the resolved DuckDB `schemaName` and SHA-256 of each exact CSV file. The snapshot builder requires and verifies that declaration for seven-column inputs, so identical CSV columns from hourly and daily exports cannot be confused.

Before writing, extraction rejects requested symbols that map to the same filename (including case-insensitive collisions), as well as existing matching files whose symbol identity conflicts with the request. If any requested symbol has no rows, the command exits with status 2 and leaves the previous generation unchanged. Successful publication atomically exchanges the complete staged directory on supported macOS and Linux filesystems; unsupported hosts or filesystems fail without replacing the current generation.
For Yahoo, choose a separate local output directory and preserve identity in the CSV:

```bash
python3 DataFetcher/GetFromDb.py \
  --out-dir path/to/yahoo-export \
  --symbol-file path/to/symbols.txt \
  --db-path path/to/yahoo-research.duckdb \
  --provider yahoo \
  --schema-name ohlcv-1h \
  --session regular \
  --adjustment-basis unknown \
  --include-provenance
```

The exporter resolves one provider/schema/session/adjustment identity and rejects
mixed rows instead of combining them. Yahoo exports retain
`adjustmentBasis=unknown` and require
`--include-provenance` because the V1 sidecar cannot represent their full
identity, and Yahoo output to the tracked `StockData/Extracted/` snapshot input
is rejected. Existing CSVs without verifiable identity are not reused for Yahoo.
The explicit `yahooRegularSession` research profile accepts complete
`(yahoo, ohlcv-1h, regular, unknown)` identity, not raw/split-adjusted labels.
The fetcher requests action columns and best-effort `get_splits()` history.
Known timestamps and ratios, query window, and distinct `known-unverified`,
`empty-unverified`, `unavailable`, or `failed` states are retained in the
`yahooSplitObservations` DuckDB table. Later empty/failed queries do not erase
prior known observations. Yahoo exports add a `splitEventInfo` column; missing
observations explicitly mean unavailable/not checked, never verified no splits.
The builder copies these observations into hash-bound `splitObservation=`
manifest records and the recorded Result warning (also visible after reopen).
Observations can include events outside the selected bar window; they are
informational, not instructions to adjust prices, volume, or holdings.
Warnings retain coverage unknown/unverified, no automatic split
adjustment, possible later-split effects, and unverified calendar completeness.
Neither smooth prices nor a price discontinuity establish split-event history. An empty symbol selection warns and
exits with status **2** without removing existing CSVs.

`--include-provenance` emits `source`, `schemaName`, `session`,
`adjustmentBasis`, and `ingestedAt` columns. The snapshot builder validates those
identity fields when all are present; it does not infer identity from the V1
sidecar or from seven-column CSVs. Unrequested CSVs are retained in a refreshed
sidecar only when their previous declaration still matches their exact bytes.

The public `exportDuckdbToCsv` helper retains its existing
**inclusive** `endTs` bound (`ts <= endTs`); Yahoo fetch and snapshot selection
remain half-open. The CLI exports the stored selection without time filters.

Optional:

```bash
python3 DataFetcher/GetFromDb.py \
  --out-dir path/to/dir \
  --symbol-file path/to/symbols.txt \
  --db-path path/to/MarketData.duckdb \
  --schema-name ohlcv-1h \
  --include-provenance
```

If **`--schema-name`** is omitted and the selection contains more than one data identity, extraction fails rather than mixing rows. Pass explicit selectors to disambiguate. The V1 sidecar is a UTF-8 line file headed by `BTE-SOURCE-MANIFEST-V1`; sorted `file=<filename>|<timeframe>|<sha256>` records hash the exact CSV bytes but do not include provider, session, or adjustment basis. Unrequested CSVs require an unchanged prior declaration. Any requested symbol with no matching rows causes status **2** and preserves the entire previous generation.

**Why two symbols can have different row counts:** trade-derived **`ohlcv-1h`** bars are emitted **per symbol**; sparse hours may be **absent** for one ticker but present for another. That is normal vendor behavior—not a CSV bug. Align series in pandas/SQL by reindexing to a fixed hourly calendar if needed.

---

## Environment variables

| Variable            | Meaning                                                                                                                                                                                                   |
| ------------------- | --------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `DATABENTO_API_KEY` | Required for `FetchDatabento.py`. Export it in the invoking shell.                                                                                                                                        |
| `STOCK_REPO_ROOT`   | Absolute path to repo root containing **`StockData/`**. Use if auto-discovery via **`StockData/Symbols.txt`** fails.                                                                                      |
| `SCHEMA_NAME`       | Default schema for **`FetchDatabento.py`** when **`--schema-name`** is not passed (default `ohlcv-1h`).                                                                                                   |
| `START_TS`          | Default ISO‑8601 UTC start for **`FetchDatabento.py`** (default `2018-05-01T00:00:00Z`).                                                                                                                  |
| `END_TS`            | Default ISO‑8601 UTC end for **`FetchDatabento.py`** (see **`DEFAULT_END_TS`** in code; bump or override with `--end-ts`; must stay **on or before** the dataset **`available_end`** to avoid **`422`**). |
| `SYMBOL_BATCH_SIZE` | Default symbols per request for **`FetchDatabento.py`** when **`--symbol-batch-size`** is not passed (**`50`**; use **`0`** for a single request for all symbols).                                        |
| `PARALLEL_BATCHES`  | Default concurrent Databento fetches for **`FetchDatabento.py`** when **`--parallel-batches`** is not passed (**`4`**; **`1`** = serial). DuckDB writes always serialized.                                |

**Repo root discovery:** Export `STOCK_REPO_ROOT` yourself when the scripts are
outside their normal checkout layout. Otherwise the fetchers and exporter walk
upward from `DataFetcher/` until they find `StockData/Symbols.txt`.

---

## Typical workflow

1. Edit **`StockData/Symbols.txt`**.
2. Choose an independent fetcher: `python3 DataFetcher/FetchDatabento.py` or `python3 DataFetcher/FetchYahoo.py --start-ts ... --end-ts ...`.
3. Run `python3 DataFetcher/GetFromDb.py` to export one selected provider identity. For Yahoo, pass `--provider yahoo --include-provenance --out-dir <local-directory>`; do not use `StockData/Extracted`.

---

## Command help

From the repository root with `.venv` activated (and **`DATABENTO_API_KEY`** exported only if using Databento):

```bash
python3 DataFetcher/FetchDatabento.py --help
python3 DataFetcher/FetchYahoo.py --help
python3 DataFetcher/GetFromDb.py --help
python3 DataFetcher/YahooDualTrackMonitor.py --help
```

---

## Local DuckDB update and mixed snapshots

The desktop app invokes `python -m DataFetcher.YahooMarketUpdate` in a separate
configured Python environment. It uses an OS-owned per-database updater lock,
publishes a baseline snapshot, and processes the existing Databento hourly symbol
universe. Absent closed UTC-hour windows are requested in at most seven-day
chunks within a recent 29-day window. Requests are paced and a Yahoo rate-limit
response stops further network requests for that cycle. The most recent two
closed hours are processed for all symbols and published before older gaps.
Existing Databento and Yahoo bars are never overwritten by the gap-fill path.
Recent unresolved hours are deferred for one hour; older provider errors are
retried after six hours and older unverified hours after seven days.
Each update phase keeps a shared DuckDB connection open while committing
individual windows, avoiding a checkpoint and small storage blocks for every
symbol. The connection closes before snapshot export and on failure.

Only a complete set of 60 unique validated minutes with positive known volume
is aggregated. Missing minutes, provider errors, unknown volume, and open hours
are not fabricated. `yahooUnresolvedHours` records unverified hours and
`yahooHistoricalCoverage` retains initial historic bounds; these can include
market closures or no-trade periods. Old data outside the recent window is not
claimed complete. **Data Gaps** displays these bounds and intervals.

The mixed exporter reads the selected DuckDB rows in one transaction, prefers
Databento at overlapping UTC-hour timestamps, and writes hash-bound source
files to a temporary directory. The snapshot builder validates complete source
identity and uses version-2 segments containing each bar's provider. The app
adopts new snapshots only between execution sessions. A verified unchanged
source manifest and segment hashes allow an existing snapshot to be reused;
`CurrentMixedSnapshot` changes atomically after successful publication.

For isolated testing, pass explicit paths to a **copy** of a database and a
scratch store. This command changes the database named by `--db-path`:

```sh
Output/MarketDataVenv/bin/python -m DataFetcher.YahooMarketUpdate \
  --db-path /path/to/database-copy.duckdb \
  --snapshot-store /path/to/scratch-data \
  --snapshot-builder /path/to/bte_snapshot_builder
```

Yahoo adjustment and volume basis, provider finality, calendar completeness,
and redistribution rights are not verified. The WebSocket preview is not
persisted as bar data. Public-release requirements remain separate.

## Dual-track Yahoo research monitor (WSS preview + 1h/1m HTTP OHLCV)

**Developer-only research tooling; not V1 release runtime data, no DuckDB writes,
and no trading/backtest authority.**

> **Authorization warning:** Do **not** connect to live Yahoo Finance HTTP or
> WebSocket endpoints until applicable authorization is established. The
> [Yahoo US Terms of Service](https://legal.yahoo.com/us/en/yahoo/terms/otos/index.html)
> prohibit automated collection without express prior permission. A successful
> connection is not authorization, and redistribution rights are not established.

The monitor splits into four focused modules:

| Module | Role |
|---|---|
| `DataFetcher/YahooDualTrackMonitor.py` | Unified dual-track JSONL CLI (`schema_version: 1`) combining WSS preview ticks and HTTP OHLCV polling (`--bar-interval 1h` default; `1m` optional) with fault isolation, degradation, stale watchdog, sanitized allowlisted error codes, isolated output worker, and POSIX `SIGTERM`/`SIGINT` cleanup (returns exit code `143` on `SIGTERM`). |
| `DataFetcher/YahooStream.py` | Unofficial Yahoo WebSocket client (`wss://streamer.finance.yahoo.com/?version=2`) using pinned `yfinance 1.8.0` `PricingData` protobuf decoding for live preview ticks (`price`, `change`, `change_percent`, `timestamp_ms`, `day_volume`, `session`). |
| `DataFetcher/YahooMinuteBars.py` | POSIX-only HTTP bar polling runner (`Ticker.history(period='5d' for 1h | '1d' for 1m, interval=..., auto_adjust=False, back_adjust=False, repair=False, prepost=False)`) with isolated worker/output subprocesses, closed-allowlist error code replies, and `SIGTERM`/zombie reaping (including Darwin `EPERM` fallback on exited session leaders). Standalone CLI stays backwards-compatible at `--bar-interval 1m`. |
| `DataFetcher/YahooMinuteBarsParser.py` | Cross-platform pure validation, OHLCV normalization (`1h`/`60m` or `1m` granularity check), closed-allowlist error classification, protocol codec, and bounded LRU `BarDeduplicationCache` (`new` / `revised` / unchanged suppression). |

### JSONL event contract (`schema_version: 1`)

Each line emitted by `YahooDualTrackMonitor.py` declares `event_type` and `track`:

- `event_type: "wss_tick_preview"`, `track: "wss"`, `is_final_ohlcv: false` —
  live preview tick from Yahoo WebSocket. Not authoritative OHLCV and not a
  verified exchange-wide trade feed; `provider_timestamp_unit` remains
  `"unknown"`.
- `event_type: "http_1m_bar"` (also accepted as `"http_bar"`), `track: "http_1m"`, `bar_interval: "1h" | "1m"`, `is_final_ohlcv: false` —
  `yfinance`-normalized HTTP OHLCV bar snapshot (`1h` default to align with the
  hourly research pipeline and avoid Yahoo's ~16-minute `1m` chart gap; `1m`
  selectable via `--bar-interval 1m`). `yfinance 1.8.0` imputes missing volume
  as `0`, so normalized `0` is emitted as `null`; upstream duplicate drops are
  unobservable. Finality is unverified, including for the current interval. `interval_provenance` and `status` remain `"unknown"`; `change`
  is `"new"` or `"revised"` from local LRU comparison, not provider finality.
- `event_type: "track_status"`, `track: "wss" | "http_1m" | "monitor"` —
  lifecycle, retry, `stale`, `degraded`, and `exhausted` states (carrying
  `bar_interval` and sanitized allowlisted `detail` codes on HTTP errors, never
  raw tracebacks or secrets). If one track exhausts retries, it emits
  `status: "degraded"` while the surviving track continues. Exit code `1` occurs
  only when both tracks exhaust.

If authorized, run from the repository root with an isolated Python 3.12+
environment containing `DataFetcher/requirements.txt` (and `websockets` for the
loopback tests):

```bash
Output/DataFetcherTestVenv/bin/python -B DataFetcher/YahooDualTrackMonitor.py \
  AAPL MSFT --bar-interval 1h --interval 60 --timeout 10 --stale-seconds 90
```

Latency, feed delay, exchange completeness, split/volume adjustment basis, and
redistribution rights remain unverified. Do not feed this monitor's output into
`StockData/Extracted`, DuckDB, Backtest, or Simulated Trading.
