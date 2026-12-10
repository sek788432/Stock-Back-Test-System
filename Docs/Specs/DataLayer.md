# Data Layer

This spec owns market-data provenance, release snapshots, chronology-safe access, and result-reference retention. It separates developer ingestion from release execution.

## 1. Status

- **Implemented:** `DataFetcher/` writes DuckDB and extracts per-symbol CSV;
  C++ `CsvBarStream` reads files under `StockData/Extracted` into memory. When
  `SourceManifest.btesource` is present, the direct reader resolves a symbol
  through its declared exact or period-to-underscore filename, enforces the
  declared timeframe, and verifies the exact-byte SHA-256 before returning
  bars. Replay's symbol picker intersects `Symbols.txt` with declared files.
  Without a sidecar, the legacy CSV form must carry a `schemaName` column for
  the Replay loader to identify its timeframe.
  Limited immutable snapshot construction accepts seven-column extracts only
  when a hash-bound source manifest declares their timeframe, and also accepts
  the explicit `schemaName` form among trailing metadata columns, including
  `GetFromDb.py --include-provenance` output. Other trailing columns are ignored. The
  builder verifies exact-byte SHA-256 against each selected CSV's source
  manifest declaration. Legacy CSVs without a sidecar must carry an explicit
  `schemaName` column; their bytes are not hash-bound. Snapshot construction
  requires the declared timeframe to match its supported hourly schema. The
  direct Replay loader accepts declared hourly and daily sources. Hourly sources can be
  aggregated to daily output; daily sources remain daily and cannot be read as
  hourly data. Other declared source timeframes return a typed schema error.
  Segment reading, selection identity, and result reference retention also
  exist for the single-symbol Backtest path.
- **Planned:** complete release snapshot pipeline,
  streaming/prefetch, synchronized multi-symbol slices, calendar/split
  manifests, and full release-profile retention.
- **Public CSV updates:** a data-only pull request may update raw
  `StockData/Extracted/*.csv`, the accompanying
  `StockData/Extracted/SourceManifest.btesource`, and, when needed,
  `StockData/Symbols.txt`. Supporting documentation-only changes that define
  or record this publication policy may accompany the data. The pull request
  must record repository-owner confirmation of redistribution rights for every
  included derived dataset and the exact SourceManifest SHA-256. It must not
  include application code, product packages or release artifacts, or split
  data; those changes use the product-release gate.
- **Blocked for public product release:** release snapshots remain blocked
  until redistribution rights for every included dataset and a verified,
  redistribution-cleared split manifest are recorded.

The existing CSV reader is a development baseline. It is not yet the release snapshot implementation and currently materializes a complete file.

## 1.1 V1 data flow

V1 separates **developer data preparation** from **application data access**.
The handoff between them is the reviewed CSV set under
`StockData/Extracted/`; DuckDB is not a V1 runtime dependency.

```text
Databento Historical API
        |
        |  DataFetcher/FetchDatabento.py
        v
StockData/MarketData.duckdb
  mutable developer ingestion and verification store
        |
        |  DataFetcher/GetFromDb.py
        v
StockData/Extracted/<FILE-STEM>.csv
  reviewed V1 data input
        |
        +--> current implementation: CsvBarStream reads CSV directly
        |
        `--> accepted release V1: release CI builds an immutable Release Snapshot
```

The boundary has these consequences:

1. `FetchDatabento.py` acquires Databento bars and validates/upserts them into
   `StockData/MarketData.duckdb` for developer use.
2. `GetFromDb.py` exports the selected DuckDB rows to one CSV per symbol under
   `StockData/Extracted/`. Its current filename mapping replaces `.` with `_`,
   so `BRK.B` is written to `BRK_B.csv`; the row retains canonical symbol
   `BRK.B`.
3. The C++ implementation reads CSV through `CsvBarStream`. With a sidecar, it
   resolves the declared filename, checks the declared source timeframe,
   requires every row's symbol to equal the requested canonical symbol, and
   verifies the file hash. This supports dotted symbols such as `BF.B` and
   `BRK.B` exported as `BF_B.csv` and `BRK_B.csv`. The Replay picker uses the
   symbol list intersected with these declarations; unsupported declarations
   remain unavailable for preview.
4. The accepted release V1 also starts from the reviewed extracted CSV files,
   but release CI converts them into the immutable, content-addressed Release
   Snapshot described below. The packaged application reads that snapshot, not
   the mutable developer DuckDB file.
5. Updating DuckDB alone cannot change application or release inputs. A change
   becomes a candidate V1 input only after re-extraction, validation, review,
   and inclusion of the resulting CSV revision.

The Release Snapshot builder uses the canonical symbol stored in each validated
row; an extract filename is transport metadata and cannot define snapshot
identity. It prefers the exact canonical filename for compatibility, then
resolves the `GetFromDb.py` period-to-underscore filename when the exact file is
absent or the source manifest declares that export. It rejects multiple
requested symbols that resolve to one CSV and rejects row-symbol mismatches.

## 2. Source roles

| Source | Role | Release runtime authority |
|---|---|---|
| Databento | Upstream developer acquisition source | No |
| `DataFetcher/` | Developer-only ingestion, validation, and extraction pipeline | No |
| `StockData/MarketData.duckdb` | Mutable developer store owned by Python | No |
| `StockData/Extracted` | Tracked input to the release snapshot build | Build input only |
| Release Snapshot | Immutable, validated, versioned application dataset | Yes |

C++ must never write the DuckDB file. V1 users cannot select an arbitrary database, import pricing data, or provide provider credentials. Database integration is deferred.

### 2.1 Seven-column source manifest

`GetFromDb.py` writes `SourceManifest.btesource` beside the extracted CSVs.
The UTF-8, LF-delimited V1 file starts with `BTE-SOURCE-MANIFEST-V1`; each
following line is `file=<filename>|<timeframe>|<sha256>`. Entries are sorted
by filename, filenames are unique, and SHA-256 is lowercase hexadecimal over
the exact CSV bytes on disk. The extractor resolves one `schemaName` per CSV;
it rejects mixed-schema exports rather than assigning one timeframe to mixed
rows. Existing unrequested CSVs are retained in the new manifest only when an
earlier declaration exists and its hash still matches.

The extractor stages the complete generation and atomically exchanges it with
the published directory on supported macOS and Linux filesystems. It rejects
case-insensitive filename collisions and preserves the previous generation
when any requested symbol has no rows or staging fails. A host without the
required atomic exchange fails without replacing an existing generation.

The snapshot builder requires a valid declaration for each selected
seven-column CSV and rejects a missing declaration, an unsupported timeframe,
or a byte hash mismatch before publishing a snapshot. The current snapshot
selection supports `ohlcv-1h`; other declared Databento schemas are not yet
selectable. If a source manifest is present, a selected CSV must be declared
even when it also has an explicit schema column. The legacy explicit
`schemaName` CSV form remains valid without a sidecar, including when other
metadata columns precede or follow it after the canonical seven OHLCV columns.
The sidecar validates
build provenance; immutable segment bytes and the snapshot manifest continue
to define runtime data identity.

## 3. Release snapshot build

Release CI, not the application runtime, builds the snapshot:

1. Read only tracked extract files from the release revision.
2. Validate schema, finite values, OHLCV invariants, symbol identity, timestamps, ordering, and duplicate policy.
3. Normalize prices to `Price` nanodollars and volume to `Quantity` microshares with checked conversion.
4. Attach the versioned US-equities calendar and verified split events.
5. Partition bars into immutable content-addressed Data Segments by symbol,
   timeframe, and UTC calendar year. Hash canonical segment bytes; file paths
   and container layout are not identity.
6. Write a manifest containing schema version, source revision, timeframe/profile, ranges, counts, segment hashes, calendar hash, split-manifest hash, and snapshot ID.
7. Re-read and verify every artifact before packaging.

The snapshot profile is `vendorExtendedHours`: every actual hourly row is eligible, including pre-market and after-hours rows. The product must not label this regular-session-only data.

When no existing `BTE_DATA_STORE`/`BTE_DATA_SNAPSHOT_ID` pair is supplied, the
root `Launch.sh` developer workflow invokes `bte_snapshot_builder` before
starting the application and selects the resulting snapshot through environment
configuration. This is a separate build-time process, not runtime CSV fallback:
the application remains read-only with respect to market data. That generated
local snapshot is limited to the three symbols currently offered by the UI and
uses the SHA-256 digest of empty content to state that calendar and split
manifests are unavailable. If both variables identify a valid existing
snapshot, the launcher uses it without rebuilding. The generated local
snapshot is not redistribution-cleared release data and cannot satisfy the
release gates below.

## 4. Release reader contract

The planned reader accepts a snapshot ID, universe, timeframe, half-open date range, and history budget. It returns `Result<T>` for discovery and access.

`ReleaseSnapshotReader::openExact` validates a persisted historical selection
against its immutable manifest and loads only the segments referenced by its
spans. It decodes those segments to validate their contents, but does not build
the merged `SnapshotSelection::bars` vector. `validateExact` performs the
identity and span check without allocating or sorting that combined vector;
callers that need selected values use `readExact` explicitly. Result catalog
summary-cache hits still call `validateExact` on each scan, and authoritative
Result opens/actions continue to perform full artifact and canonical-record
validation.

- Bars are emitted in stable timestamp then symbol order.
- One `MarketSlice` contains the actual bars available at one timestamp.
- Missing bars remain absent; strategy and indicator history is never forward-filled.
- A portfolio may use its last actual mark only when explicitly labeled stale.
- History cannot pass the current strategy timestamp.
- Executable history is capped at 10,000 bars per symbol and 5,000,000 retained bars across the universe; excess requests fail, not truncate.
- Streaming and bounded prefetch are required; release execution must not materialize the entire universe.

Project-owned `stockbt` receives chronology-safe current/past views without
physical snapshot paths. There is no full-snapshot research API.

### 4.1 Task 17 prior data-day close lookup

The limited single-symbol Backtest path can request the last source row for a
symbol strictly before a UTC-midnight boundary from its already-open immutable
snapshot reader. The lookup returns at most one fixed-point close and its
timestamp: the latest available row, even when the previous data day is many
calendar dates earlier. A date with no rows does not count. A boundary that is
not UTC midnight is rejected, so rows from the current UTC date cannot enter
the reference. Missing history remains absent; runtime CSV and download
fallbacks are not used.

The persisted binding stores this value in the separate
`SnapshotSelection::preRangeDataDayClose` field and forwards its converted
price to Strategy. It never appends the history row to `SnapshotSelection::bars`
or changes the selected Result span. The existing `snapshotId` in the selection
identity identifies the immutable source for both execution bars and this
lookup. Contract coverage includes boundary-date exclusion, long gaps,
cancellation, empty history, and source-file mutation after snapshot creation.

### 4.2 Task 18 historical UTC data-day summaries

The limited Backtest path can also request up to 10,000 completed data-day
summaries before a UTC-midnight boundary from the same open immutable snapshot.
The result contains at most the requested number of available UTC dates in
chronological order. Dates with no source rows are skipped; all actual rows on
each included date contribute to its maximum high and minimum low, and the
final chronological row supplies its close. The boundary date is excluded in
full, including any rows earlier than the first selected bar. A zero or
non-midnight request is rejected, and cancellation is honored during lookup.

The Backtest binding converts these fixed-point summaries to Strategy values
without adding them to selected bars, Result spans, processed-bar counts, or
Replay candles. Snapshot summaries remain stable if the source CSV changes
after snapshot construction.

### 4.3 Canonical Data Segment bytes

Data Segment schema `1.0` is one byte stream in this exact order. Every integer
uses unsigned or two's-complement big-endian encoding as stated; strings are
their exact validated UTF-8 bytes without a terminator.

| Field | Encoding |
|---|---|
| Domain separator | ASCII bytes `BTE-DATA-SEGMENT`, followed by one zero byte |
| Schema | unsigned 16-bit major, then unsigned 16-bit minor |
| Symbol | unsigned 16-bit byte length, then UTF-8 bytes |
| Timeframe | unsigned 16-bit byte length, then UTF-8 bytes |
| UTC year | signed 32-bit integer |
| Row count | unsigned 64-bit integer |
| Rows | exactly `row count` records using the layout below |

Each row is exactly six signed 64-bit integers: UTC Unix epoch milliseconds,
open nanodollars, high nanodollars, low nanodollars, close nanodollars, volume
microshares, in that order. Rows are strictly ascending by timestamp. A row
outside the header's UTC year, a duplicate/nonascending timestamp, invalid
UTF-8, an invalid OHLCV value, trailing bytes, or a count/length mismatch makes
the segment invalid.

The segment ID is lowercase hexadecimal SHA-256 over the complete byte stream,
including the domain separator and header. Paths, compression, archive
containers, filesystem metadata, and manifest ordering are excluded. A change
to any byte-level rule requires a new schema major; readers never reinterpret
old bytes under a newer schema.

## 5. Calendar and corporate actions

The snapshot carries one canonical calendar byte stream. Calendar schema `1.0`
starts with ASCII `BTE-TRADING-CALENDAR` plus one zero byte, unsigned 16-bit
big-endian major and minor versions, an unsigned 16-bit length plus the exact
UTF-8 timezone ID (`America/New_York` for V1), then an unsigned 64-bit row count.

There is exactly one fixed-width row for every Gregorian civil date in the
manifest's inclusive covered range, strictly ascending with no gap or
duplicate. Each row contains, in order:

- signed 32-bit `YYYYMMDD`;
- unsigned 8-bit trading-day flag (`0` closed, `1` trading day; other values
  invalid);
- signed 64-bit extended-session open UTC epoch milliseconds;
- signed 64-bit regular-session open UTC epoch milliseconds;
- signed 64-bit regular-session close UTC epoch milliseconds;
- signed 64-bit extended-session close UTC epoch milliseconds.

All integers are big-endian. A closed date, including weekends and holidays,
uses zero for all four timestamps. A trading date requires strictly increasing
nonzero boundaries; an early close is represented by its actual regular and
extended close timestamps. Invalid dates, flags, order, boundaries, count, or
trailing bytes reject the calendar. `calendarHash` is lowercase hexadecimal
SHA-256 over the complete stream. Runtime timezone-database interpretation,
holiday names, paths, and container layout are excluded from identity. A
byte-level change requires a new schema major. The manifest field containing
this digest is `calendarHash`; it is external to the hashed stream.

- DAY expiry uses this calendar.
- A verified split is applied before the first executable slice on its effective exchange date, or before the symbol's next actual bar if none exists that date.
- Positions, average cost, active orders, reservations, and relevant indicator history adjust together.
- Split remainder handling follows the fixed-point policy and emits a persisted adjustment.
- Price gaps must never be used to infer a split.
- Dividends are not modeled in V1. Results record `dividendAccounting: excluded` and disclose price-return limitations for both long and short strategies.

## 6. Result references and retention

A `.bteresult` stores snapshot/segment IDs and hashes, not duplicate OHLCV.

- Referenced Data Segments are retained while any non-purged result needs them.
- Published snapshots independently retain all their segments until explicit
  snapshot removal. Removal archives the immutable manifest so Results can
  still resolve their pinned spans, and releases the snapshot's segment pins.
  Daily Replay marks a day partial when complete source-day coverage is no
  longer available after snapshot removal.
- Snapshot publication writes segment bytes to temporary sibling files and
  atomically renames completed files into place. Publication recovery clears
  abandoned temporary files, releases pins for unpublished snapshots, and
  moves unreferenced unpublished segments to Data Trash before another build.
  A duplicate active file is removed only when the matching Data Trash copy is
  a regular file whose bytes validate against the segment ID. If that copy is
  unavailable or corrupt, recovery fails and preserves the active file.
- The Issue 10 safety implementation acquires a per-Result SQLite lease and
  pins distinct immutable segments before Staging or an imported artifact can
  become visible. Pins remain through Drafts, Results, and Trash. Recovery takes
  ownership before reading Staging and verifies references before exposing a
  recovered draft. This is implemented and covered by store and child-process
  tests; PR #82 passed exact-head local RunTest/Quality and required remote
  gates. Native save/relaunch and Results lifecycle acceptance passed on
  2026-10-21. See the
  [safety design](ResultPersistenceSafetyDesign.md).
- K-line Replay resolves those exact segments and validates their hashes.
- Missing referenced data yields `DataSnapshotUnavailable`; it never silently substitutes newer data.
- Imported results validate result schema, canonical hash, snapshot identity,
  segment hashes, and Runtime Profile metadata syntax/hash fields before replay.
  Runtime Profile availability is not required because replay never executes
  embedded source.
- Result deletion uses recoverable Trash first. Active and trashed results pin
  their segments. After 30 days, purging a result releases those references;
  an unreferenced Data Segment moves to Data Trash and becomes permanently
  removable after its own 30-day recovery period.
- Segment release is recoverable across a process exit between moving the last
  referenced segment to Data Trash and committing its SQLite reference
  deletion. A retry validates the existing trashed segment and completes the
  release; if the database transaction rolls back, the reference remains and
  release attempts to restore the segment to the active directory. If that
  filesystem restore fails, a later retry can finish from the validated Trash
  copy.

## 7. Public data publication gates

### Raw extracted CSV updates

A public data-only pull request may update raw
`StockData/Extracted/*.csv`, `StockData/Extracted/SourceManifest.btesource`,
and, when needed, `StockData/Symbols.txt`. It may also include documentation-
only changes that define or record this publication policy. It must not include
application code, product packages or release artifacts, or split data; those
changes use the product-release gate. Its evidence must record:

- repository-owner confirmation of the right to publicly redistribute every
  included derived dataset, naming the upstream source and permitted use;
- the exact SHA-256 of `SourceManifest.btesource`, whose entries bind every CSV
  to its timeframe and exact-byte SHA-256.

A data-only update that contains no split data does not need to establish
split-manifest rights. The pull request must not describe those raw bars as
split-adjusted or as a release snapshot.

### Public product releases

Before a public product artifact includes a Release Snapshot, its evidence must
record:

- the right to redistribute every included derived dataset;
- the verified, redistribution-cleared split manifest, including its source
  and redistribution terms;
- the exact snapshot hashes covered by that evidence.

Until all product-release evidence exists, snapshot tooling may be developed
and tested with repository fixtures, but a public data-bearing product release
is **Blocked**.

## 8. Verification requirements

- Unit tests: positive, negative, and boundary behavior for parsing, normalization, range selection, gaps, duplicate timestamps, seek/history limits, calendar edges, and split adjustment.
- Contract/integration tests: extract-to-snapshot conversion, manifest/hash validation, deterministic segment generation, bounded streaming, `.bteresult` reference resolution, and missing/corrupt segment errors.
- The performance-test implementation must provide a checked-in deterministic
  synthetic-fixture generator for 100
  symbols by 10,000 hourly bars (1,000,000 bars total). Symbols are `BTE000`
  through `BTE099`; all symbols have one bar at each consecutive UTC hour from
  `2020-01-01T00:00:00Z`. For symbol index `s` and timestamp index `t`, in
  authoritative integer units:
  - `open = 100000000000 + s * 1000000000 + t * 10000` nanodollars;
  - `close = open + (((t + s) % 3) - 1) * 1000` nanodollars;
  - `high = max(open, close) + 2000` nanodollars;
  - `low = min(open, close) - 2000` nanodollars;
  - `volume = 1000000000 + s * 1000000 + (t % 100) * 1000` microshares.
- That implementation must check in the generator, manifest, and expected
  SHA-256 identities as fixture authority; generated data remains build output
  rather than tracked repository data.
- The implementation must add a checked-in `benchmark` configure/build preset
  that inherits `release`, enables `BTE_BUILD_TESTS=ON` and
  `BTE_BUILD_BENCHMARKS=ON`, and builds the registered
  `bte_data_benchmark` target. Until that preset, option, target, and fixture
  exist, this is **Planned / not merge-blocking**.
- Measure five fresh-process `bte_data_benchmark` runs on the
  standard GitHub-hosted `ubuntu-24.04` x64 runner. Record runner image release,
  CPU model/core count, RAM, application revision, preset, and all raw samples.
  The median must produce the first usable slice within two seconds, sustain at
  least 100,000 bars/second from that slice through final consumption, and keep
  peak resident memory no more than 768 MiB above the post-initialization,
  pre-open process baseline.
- A check is merge-blocking only after its implementation exists and the workflow requires it.
