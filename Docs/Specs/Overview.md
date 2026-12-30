# Overview and Flow

This is the entry point for the desktop backtester. Detailed contracts use
descriptive filenames in the [specification index](README.md); the
[engine and release-data decision](../Decisions/ImportantDecisions.md#engine-and-release-data-authority)
records the governing rationale.

## 1. Product

The planned product is a cross-platform C++20/Qt desktop application for a single local user to:

- Author a Strategy through Selectable Conditions or a Python Script Strategy.
- Run both modes through the same project-owned C++ backtest engine.
- Inspect orders, fills, positions, costs, margin events, metrics, and diagnostics.
- Replay a completed or diagnostic Backtest Result against its referenced K-line data.
- Save reusable Strategies separately from stored Backtest Results.

Native plugins, AI-assisted authoring, a canonical Stock Screener, and advanced
multi-run concurrency are outside the accepted product scope.

## 2. Delivery status

| Status | Meaning |
|---|---|
| **Implemented** | Present in the repository and covered by the current registered tests. |
| **Planned** | Accepted contract; implementation or complete verification has not landed. |
| **Blocked** | Must not ship until the named prerequisite is resolved. |

### Implemented

- C++20 Core, CSV-backed data loading, a basic bar-step replay, and Qt replay UI.
- A limited C++ Engine and Backtest page with a fixed starter strategy and a
  Selectable Conditions strategy: flat ALL/ANY buy and sell groups over bar
  fields, prior-actual-bar and previous UTC data-day close change percentages,
  and the implemented indicator catalog;
  whole-share market orders; next-actual-bar-open
  execution; fixed slippage; affordability rejection; final-close
  open-position marking; and a multi-fill trade log.
- `DataFetcher/` developer pipeline for Databento ingestion into DuckDB and tracked CSV extraction.
- Local background hourly market updates for the configured user-owned DuckDB,
  including conservative Yahoo minute-to-hour fallback, visible unverified
  intervals, and immutable source-tagged mixed snapshots. This is research data.
- Standalone macOS/POSIX developer dual-track Yahoo research monitor
  (`DataFetcher/YahooDualTrackMonitor.py`, `YahooStream.py`,
  `YahooMinuteBars.py`, `YahooMinuteBarsParser.py`) and an isolated Qt
  **Market Monitor** tab (`QProcess` JSONL consumer, manual start only, no DB
  or Engine coupling, no bundled runtime changes). Live Yahoo access requires
  separate Terms of Service authorization.
- Internal Python backend: bounded canonical protocol, owned POSIX process,
  bootstrap, runtime-manifest verification, typed Strategy adapter, C++ SMA
  scheduling, bounded actual-bar history, schema-3 provenance, and bounded
  durable diagnostics. The optional macOS Apple Silicon app build assembles
  the locked CPython profile, imports its pinned packages, and verifies the
  embedded files; the default developer build omits that profile.
- First-milestone Python UI and integration: recoverable editor draft,
  `.py` import/export, managed-worker Validate, frozen Backtest handoff,
  consent, Run/Cancel, and three-run reproducibility evidence/coordinator.
  Python actions report a structured runtime-unavailable diagnostic in the
  default build. Use the documented bundled-runtime build to include CPython
  and its pinned packages so end users do not install Python separately.
- Limited immutable snapshot/segment support and transactional SQLite
  `.bteresult` storage for the single-symbol Backtest path, with persisted
  order/fill/post-slice portfolio presentation in Replay. The owning
  [Engine, Replay, P&L, and Results specification](EngineReplayPnL.md) records
  the supported contract and remaining product scope.

### Planned

- General canonical C++ strategy execution, synchronized `MarketSlice`, broker
  and margin modeling, complete accounting/metrics, and deterministic event
  sequencing beyond the limited starter run.
- The complete typed C++ Selectable Conditions contract, signed Python-runtime
  installer/release-baseline verification, and end-to-end macOS edit-to-Replay
  manual acceptance. The optional macOS app bundle already assembles and
  verifies the pinned profile. The internal schema-2 copy-migration operation
  is implemented, but its Results UI action remains planned. The implemented
  conditions slice remains limited to the indicators, comparisons, sizing, and
  actions listed above.
- Immutable release snapshots generated from `StockData/Extracted`.
- Complete fixed-point accounting and the remaining canonical result families.
- Complete K-line result replay, packaging, and release-profile retention.

### Public data publication status

- **Raw CSV updates:** narrowly scoped data-only pull requests may update
  extracted CSVs, their SourceManifest, and Symbols.txt when needed, with
  related documentation-only policy changes. They require repository-owner
  redistribution-rights confirmation for each dataset and the exact manifest
  hash. They may not include application code, product packages or release
  artifacts, or split data. See [Data Layer](DataLayer.md) §7.
- **Public product data release:** blocked until evidence records rights for
  each included dataset, a verified redistribution-cleared split manifest with
  its source and terms, and the exact snapshot hashes.

The raw CSV publication evidence does not satisfy or remove the separate
product-release requirements.

## 3. Canonical flow

1. Release CI validates tracked extracts and, after the blockers are cleared, builds a hashed immutable Release Snapshot and calendar.
2. The user selects a snapshot, universe, time range, capital, cost profile, and Strategy to create a Run Configuration.
3. Selectable Conditions become a typed C++ plan. A Python Script Strategy runs
   in a fresh worker and receives chronology-safe slices/history.
4. The C++ engine alone evaluates orders, applies fills, updates accounting and margin, and produces canonical events.
5. The result writer stages a `.bteresult` file, commits typed records, and
   validates its canonical hash into a recoverable terminal draft. Explicit
   **Save Result** or **Save & Replay** publishes that same Result ID to the
   active library through no-clobber promotion; completing execution alone
   does not publish it. Live-writer ownership, pin-before-visibility and
   per-slice durability and conservative recovery are implemented. Their
   detailed contract is in [Result Persistence Safety Design](ResultPersistenceSafetyDesign.md).
6. K-line Replay reads the result and its retained content-addressed Data Segments; it does not rerun a second engine.

## 4. Authority and constraints

- C++ owns market data presented to executable strategies, chronology, execution, portfolio state, and persistence.
- Python may propose commands but cannot mutate engine state or replace bars.
- Runtime Strategy package installation, provider credentials, and arbitrary `pip install` are out of V1 scope. The separately configured local research updater fetches market data without modifying tracked release inputs.
- Backtests use actual rows from the selected profile. `vendorExtendedHours`
  includes extended-hours bars. Explicit `yahooRegularSession` snapshots and
  recorded backtests support local research with unknown basis and durable
  warnings: best-effort or unavailable split events, coverage unknown/unverified, no automatic
  split adjustment, and calendar completeness unverified. Missing bars stay absent.
- Splits require verified metadata. The current local snapshot builder stores
  a split-manifest hash and best-effort unverified event observations, so its snapshots
  are not corporate-action-safe for Yahoo backtests. Dividends are excluded
  and every result states that it is price-return rather than total-return.
- Public backend failures use `bte::core::Result<T>`; exceptions do not cross module seams.

## 5. Where details live

| Spec | Authority |
|---|---|
| [`Architecture.md`](Architecture.md) | Modules, seams, processes, and threading |
| [`BackendCore.md`](BackendCore.md) | Core values, precision, errors, and statuses |
| [`DataLayer.md`](DataLayer.md) | Release snapshots, developer ingestion, and retention |
| [`StrategyAuthoring.md`](StrategyAuthoring.md) | Selectable Conditions and Python strategy contract |
| [`EngineReplayPnL.md`](EngineReplayPnL.md) | Event sequence, execution, accounting, metrics, and replay |
| [`CiDevFlow.md`](CiDevFlow.md) | Checks that are implemented versus planned |
| [`BacktestReplayProduct.md`](BacktestReplayProduct.md) | Strategy, Backtest, Result, and Replay workflows |

Deeper specs refine this overview but may not contradict it. If two specs overlap, the spec named in this table owns the concept.
