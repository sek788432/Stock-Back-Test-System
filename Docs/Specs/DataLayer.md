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
  `GetFromDb.py --include-provenance` output. Other trailing columns are ignored except the provider identity and split observations described below. The
  builder verifies exact-byte SHA-256 against each selected CSV's source
  manifest declaration. Legacy CSVs without a sidecar must carry an explicit
  `schemaName` column; their bytes are not hash-bound. Snapshot construction
  requires the declared timeframe to match its supported hourly schema. The
  direct Replay loader accepts declared hourly and daily sources. Hourly sources can be
  aggregated to daily output; daily sources remain daily and cannot be read as
  hourly data. Other declared source timeframes return a typed schema error.
- **Implemented:** Explicit `yahooRegularSession` local research snapshots accept
  only complete Yahoo regular-session hourly identity with `unknown` adjustment
  basis. A hash-bound readable research warning is required on open; older Yahoo
  manifests without it remain rejected. A caller's split hash is not coverage
  evidence. Recorded Yahoo backtests persist the same limitation as a warning.
  When `source`, `session`, and `adjustmentBasis` are present, the default
  `vendorExtendedHours` profile accepts only `(databento, all, raw)`.
  `yahooRegularSession` requires complete `(yahoo, regular, unknown)` identity;
  `raw` and `splitAdjusted` are rejected. Manifest and selection retain the profile.
  Simulated Trading (schema 4) explicitly rejects `yahooRegularSession` research
  snapshots before opening or staging a session result.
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
Databento Historical API                 Yahoo Finance (yfinance)
        | FetchDatabento.py                       | FetchYahoo.py
        +-------------------+----------------------+
                            v
                 StockData/MarketData.duckdb
                   mutable developer store
                            |
                     GetFromDb.py
              one named identity per export
                            v
                   per-symbol CSV files
      Databento: default vendorExtendedHours snapshot profile
      Yahoo: explicit yahooRegularSession research profile, unknown split basis
```

The boundary has these consequences:

1. `FetchDatabento.py` acquires Databento bars and stores them with the
   identity `(databento, schemaName, all, raw)`.
2. `FetchYahoo.py` independently acquires Yahoo Finance `1h` history for the
   regular US equity session. It requests `auto_adjust=False`, but that disables
   yfinance's local auto-adjust step; it does not establish Yahoo's split basis.
   The adapter keeps the provider's half-hour session labels, converts
   timezone-aware labels to UTC, and stores returned OHLC rather than `Adj
   Close`. Its identity is `(yahoo, ohlcv-1h, regular, unknown)`. This is a
   historical developer source, not a real-time feed or permission to
   redistribute the data.
3. `GetFromDb.py` exports one resolved identity per run. An export that matches
   multiple providers, schemas, sessions, or price bases fails rather than
   combining rows. Yahoo exports require `--include-provenance` and a separate
   local output directory; the exporter rejects `StockData/Extracted` because
   the V1 source manifest cannot record Yahoo's full identity.
4. The C++ implementation reads CSV through `CsvBarStream`. With a sidecar, it
   resolves the declared filename, checks the declared source timeframe,
   requires every row's symbol to equal the requested canonical symbol, and
   verifies the file hash. This supports dotted symbols such as `BF.B` and
   `BRK.B` exported as `BF_B.csv` and `BRK_B.csv`. The Replay picker uses the
   symbol list intersected with these declarations; unsupported declarations
   remain unavailable for preview.
5. Release CI builds the default `vendorExtendedHours` profile from reviewed
   Databento extracts. Explicit `yahooRegularSession` research snapshots persist
   a required readable warning in their hashed manifest, and recorded results
   carry that warning through reopen and Results presentation. The current
   fetcher retains best-effort known split timestamps/ratios and distinct empty,
   failed, or unavailable query states. The builder retains these observations
   in the hashed manifest and Result warning, never as complete coverage. An arbitrary split
   hash is not proof of coverage. Yahoo
   prices have unknown adjustment basis, and a later split may affect historic
   prices even when no split occurs in the backtest window. Local research does
   not grant redistribution rights.
6. Updating DuckDB alone cannot change public-release inputs. Local research
   snapshots may be rebuilt from the user-owned database by the updater below;
   public V1 inputs still require re-extraction, validation, review, and
   inclusion of the resulting CSV revision.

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
| Yahoo Finance via `yfinance` | Local research source: regular-session hourly history, separately aggregated minute fallback, and standalone WSS/HTTP preview. The preview itself is not written to DuckDB. | No |
| `DataFetcher/` | Developer-only ingestion, validation, and extraction pipeline | No |
| `StockData/MarketData.duckdb` | Mutable, user-owned local store written by the Python updater | No |
| `StockData/Extracted` | Tracked input to the release snapshot build | Build input only |
| Release Snapshot | Immutable, validated, versioned application dataset | Yes |

C++ never writes the DuckDB file directly. The local user-owned updater described below is separate from V1 release data and writes through its Python process; the V1 public-release pipeline remains unchanged.

### 2.0 Local automatic research updates

The desktop launcher configures a local background Python updater when the
user-owned `StockData/MarketData.duckdb` exists. It publishes a baseline
immutable snapshot, updates the existing Databento symbol universe, and runs
again hourly while the app is open. A process lock prevents overlapping updater
instances. Existing Databento and Yahoo rows are not overwritten by gap fills;
requests cover only UTC-hour windows with no aligned stored row. Each Yahoo
request is bounded to seven days. The recent scan covers at most 29 days because
Yahoo minute availability is limited; old history and intervals outside that
window are retained as unverified. This is local research data, not a public
release input.

Yahoo 1-minute input must match its symbol and requested granularity. Exactly 60
unique UTC minutes with finite valid OHLC and positive known volume are required
to create a closed UTC-hour bar. Zero normalized volume is rejected because the
provider adapter can impute missing volume as zero. Incomplete periods, provider
errors, and expired unverified hours remain recorded in `yahooUnresolvedHours`;
`yahooHistoricalCoverage` preserves the initial unverified historical bounds.
These intervals can include market closures or no-trade periods and are not
proof that a trade occurred. The UI lists them as unverified.

The `mixedAlignedHourly` profile requires hash-bound source CSV declarations,
exact UTC-hour timestamps, and `(databento, ohlcv-1h, all, raw)` or `(yahoo,
ohlcv-1h, all, unknown)` row identity. Version-2 segments encode the provider
for each row and hash it with the OHLCV values. The snapshot manifest binds the
input manifest hash, segment size, warnings, and segment identities. A run
captures one immutable selection, so later store updates cannot change an
existing Backtest or Simulated Trading session. Snapshot manifest summaries
validate the manifest; selected symbols' segments are validated when opened.
Unchanged input snapshots may be reused only after the manifest and each segment
hash are checked. The saved pointer is atomically replaced after publication.

The local updater uses a separately installed Python environment; it does not
modify the managed Strategy runtime. Yahoo WebSocket quotes remain ephemeral
preview values. Yahoo price, volume, split, and finality semantics are not
certified; the persistent research warning is not a market-data quality claim.

### 2.1 Seven-column source manifest

`GetFromDb.py` writes `SourceManifest.btesource` beside the extracted CSVs.
The UTF-8, LF-delimited V1 file starts with `BTE-SOURCE-MANIFEST-V1`; each
following line is `file=<filename>|<timeframe>|<sha256>`. Entries are sorted
by filename, filenames are unique, and SHA-256 is lowercase hexadecimal over
the exact CSV bytes on disk. The extractor resolves one `schemaName` per CSV;
it rejects mixed-schema exports rather than assigning one timeframe to mixed
rows. Existing unrequested CSVs are retained in the new manifest only when an
earlier declaration exists and its hash still matches. Dot/underscore filename
aliases and duplicate requested symbols are rejected before writes. The legacy Python export helper uses an inclusive
`endTs`; Yahoo acquisition and snapshot reads use half-open ranges. The export
CLI itself has no time-window options.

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

The V1 source manifest records only the timeframe and exact CSV SHA-256. It
contains no provider, session, or adjustment-basis fields. The extractor's
`--include-provenance` CSV columns carry those fields when requested, but that
does not upgrade the V1 manifest. A seven-column CSV plus V1 manifest therefore
cannot prove its provider identity; callers must not infer one from the
manifest.

### 2.2 Provider and bar identity

Each stored bar is identified by `(provider, schemaName, session,
adjustmentBasis)` in addition to `(symbol, ts)`. Databento rows use `all` session
and `raw` prices. Yahoo history uses `ohlcv-1h`, `regular` US-market session,
and `unknown` split-adjustment basis. The Yahoo adapter requests `prepost=False`
and `auto_adjust=False`, does not use `Adj Close`, and keeps the provider's
hourly bar labels when converting timezone-aware timestamps to UTC. This does
not prove Yahoo returned unsplit prices. Historical Yahoo prices are generally
already split-adjusted, but exceptions are possible; neither an individual
series' price basis nor its volume basis is verified by this integration.

The yfinance [price-repair documentation](https://ranaroussi.github.io/yfinance/advanced/price_repair.html)
describes missing split adjustments in Yahoo history, and its
[split-repair tests](https://github.com/ranaroussi/yfinance/blob/main/tests/test_price_repair.py)
include a pre-split case. This repair path is separate from `auto_adjust`; the
fetcher sets `repair=False`. Netflix's [10-for-1 split announcement](https://ir.netflix.net/investor-news-and-events/financial-releases/press-release-details/2025/Netflix-Announces-Ten-For-One-Stock-Split/)
states that split-adjusted trading began on 2025-11-17. A live yfinance 1.8.0
probe covering 2025-11-13 through 2025-11-19 returned NFLX hourly prices near
$110 to $115 on both sides of the provider-reported split. The pre-split prices
being on the post-split scale is an inference from that observation and the
announced ratio, not a guarantee about other symbols or dates. The adapter
therefore records Yahoo basis as `unknown`, not `raw` or `splitAdjusted`.

An export must resolve to one full identity. `GetFromDb.py` rejects mixed
identities, requires `--include-provenance` for Yahoo, and refuses to write Yahoo
CSVs under the tracked `StockData/Extracted` snapshot input. The default
`vendorExtendedHours` profile accepts provider `databento`, session `all`, and
adjustment basis `raw` when all three identity fields appear. Legacy explicit
Databento CSVs without complete provenance remain supported. The explicit
`yahooRegularSession` profile requires `yahoo`, `regular`, and `unknown`.
Its split-manifest hash does not certify coverage. Best-effort Yahoo event
observations from `splitEventInfo` CSV metadata are retained separately; absent
metadata explicitly records unavailable/not checked. Do not manually relabel Yahoo exports as raw. The supported
local research path preserves source OHLCV unchanged and never automatically
adjusts prices, volumes, or holdings for splits. Its warning explicitly states
unknown/unverified split coverage, best-effort or unavailable events, unverified calendar
completeness, and possible later-split effects outside the selected window.
A smooth series does not prove no split, and a discontinuity is not proof of one.
Yahoo data is for local research only;
this integration does not grant permission to redistribute it.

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

These are the release-pipeline requirements. The current local snapshot builder
records a split-manifest hash and best-effort informational split observations,
but does not validate complete corporate-action coverage or implement step 4.

`vendorExtendedHours` remains the default snapshot profile. It accepts rows with
provider `databento` and session `all`, including pre-market and after-hours
bars. The explicit `yahooRegularSession` research profile accepts unknown-basis
bars with complete identity. Its manifest adds `researchWarning=` immediately
after `splitManifestHash`; the reader requires the exact supported warning.
Optional `splitObservation=` lines before the segments preserve per-symbol
provider timestamps, ratios, query scope and state from the `splitEventInfo`
CSV column. Each individual observation is limited to 1,024 bytes and the
combined per-row field to 65,536 bytes; larger fields fail explicitly rather
than dropping observations. The same limits are validated when reopening the
manifest. Without that column each symbol receives an explicit
`state=unavailable;coverage=unverified;reason=not-checked` observation. The
fetcher keeps action columns and best-effort `get_splits()` observations in
`yahooSplitObservations`; export retains all prior observations for each symbol,
including events outside the fetched/selected window. These records do not
certify coverage, adjustment basis, or future split safety and never trigger
price, volume, or holding adjustments. The same full warning is printed by the
builder and persisted by recorded backtests. CSV observations are read from the
same bytes validated against the source hash; segment OHLCV bytes are unchanged.
The builder also prints it to stderr, leaving the snapshot ID alone on stdout.
A declared `raw` value is rejected: it is not proof of adjustment or coverage.
Yahoo snapshots remain unsuitable for public redistribution.

When no existing `BTE_DATA_STORE`/`BTE_DATA_SNAPSHOT_ID` pair is supplied,
`Launch.sh` uses a previously published `CurrentMixedSnapshot` if the local
DuckDB exists, or starts without a selection until the background updater
publishes one. Without a local DuckDB it builds the tracked developer CSV
snapshot. An explicitly supplied valid store and ID pair remains supported.
These local snapshots use the empty-content SHA-256 for unavailable calendar
and split manifests and do not satisfy public-release gates.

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

The implemented local `mixedAlignedHourly` segment format is distinct from the
planned schema above: it uses ASCII `BTEDATA1`, an unsigned 64-bit version `2`,
a length-prefixed symbol, unsigned 64-bit row count, and seven unsigned or
signed 64-bit big-endian fields per row. The first six carry the existing
millisecond/OHLCV values; the last is provider `1` for Databento or `2` for
Yahoo. Version-1 segments retain their original six-field encoding and do not
claim per-row source identity. The segment hash includes the version and every
provider value.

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
