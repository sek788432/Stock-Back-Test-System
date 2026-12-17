# Result Persistence Safety Design

**Status:** R1–R3 are implemented; see §9 for verification status.

**Owners:** [Engine/Results](EngineReplayPnL.md), [Data](DataLayer.md),
[Frontend](FrontendQt.md), and the
[storage decision](../Decisions/ImportantDecisions.md#canonical-result-storage-and-lifecycle).

## 1. Intent and current gaps

The user must not lose completed Backtest bars because another app process
opens Results or because execution crashes before Save. Save Result and Save &
Replay still publish the same completed or diagnostic draft, without rerunning
Engine. A recovered interrupted run is never presented as Completed.

The implemented protocol uses a per-Result SQLite lease, retention before
visibility, an atomic write for each completed bar, and recovery limited to
the committed prefix. These operational fields do not change schema-2
canonical identity.

## 2. Scope and unchanged contracts

- Retain SQLite 3.53.4, the pinned manifest and existing module dependency graph.
- Keep backend code Qt-independent and SQLite private to Results/Data.
- Keep canonical Result schemas 2 and 3, framing, numeric policy, record order
  and successful-run hashes unchanged. Lease metadata is operational, not
  canonical.
- Apply the completed-bar protocol to the implemented single-symbol starter
  and selectable Engine paths. Do not claim general multi-symbol execution.
- Do not add Simulated Trading records to schema 2/3. Schema 4 adds the separate
  typed Simulated Trading event stream and follows the same lease, pin-before-
  visibility, transactional commit and committed-prefix recovery guarantees
  specified in §10 of this document.
- No resume-from-crash execution, official session calendar or provider
  integration is introduced by the Simulated Trading schema.
- Preserve legacy unleased Staging and report it. Do not auto-delete, move,
  quarantine, finalize or release its references.
- Concurrent supported processes must all use this protocol. It cannot prevent
  an older executable or an unrelated tool that ignores leases from modifying
  files; mixed old/new writers against the same store are unsupported.
- Support local filesystems with SQLite's locking and synchronization semantics.
  Do not claim network-filesystem or faulty-storage power-loss guarantees.

## 2.1 Approaches considered

- A process-local mutex/path registry is insufficient by itself for
  cross-process coordination: a second app process cannot observe it, and
  process death erases its state. A per-catalog in-process mutex serializes
  same-process open and initialization of one canonical catalog path,
  including WAL and synchronous pragmas, table creation, and schema migrations.
  SQLite locking remains responsible for cross-process migration coordination.
- One lifetime transaction on the global catalog database would serialize
  unrelated Result IDs and couple catalog availability to a long Backtest.
- **Selected:** a per-Result SQLite lease file, with a separate short retention
  transaction and per-bar artifact transaction. This isolates unrelated runs
  while allowing SQLite's local-filesystem locks to coordinate processes.

## 3. Writer ownership

Use a private per-result SQLite lease database at
`Leases/<resultId>.sqlite3`, separate from the canonical artifact. A Results-owned
RAII lease holds one connection and a live `BEGIN EXCLUSIVE` transaction using
rollback-journal mode. Creating its versioned metadata and acquiring ownership
finish before Staging is created. The lifetime transaction does not contain
canonical records; completed-bar commits use the artifact's separate connection.

Configure this lease database for rollback-journal `DELETE` mode and
`synchronous=EXTRA`; WAL is not permitted for the lease because it does not
provide the required exclusive-reader exclusion. `EXTRA` also syncs the journal
directory after rollback-journal deletion at commit. Set a zero busy timeout
for lease acquisition. Map both `SQLITE_BUSY` and `SQLITE_LOCKED` to a typed
`resourceBusy` error; never wait while scanning another process's Staging file.
Create a new lease file exclusively, commit its versioned identity metadata,
then acquire the lifetime exclusive transaction before creating any recoverable
artifact. If another process wins the brief post-initialization acquisition
race, this attempt returns busy and creates no artifact. Existing lease
metadata is read only after the exclusive lock is held and validated.

The existing process-local registry may reject a duplicate same-process
acquisition, but its mutex protects only registry lookup/update; it is never
held over disk I/O or for the lease lifetime. It is not the cross-process
authority.

The lease metadata identifies protocol version 1 and its Result ID. It excludes
PID liveness, expiry timers and wall-clock-based stealing. Recovery attempts
ownership non-blockingly: `SQLITE_BUSY` means skip the artifact without reading,
moving or editing it. Other acquisition/validation errors preserve it and
produce a structured notice. An absent lease for an existing Staging artifact
means legacy-unleased, not permission to create a lease and claim ownership.

For an existing lease, acquire the transaction before validating its metadata.
Do not change journal mode or recreate the lease during inspection. Reject a
wrong Result ID/version or unsupported mode. New lease creation uses the same
collision-safe allocation discipline as result artifacts; competing processes
must never overwrite an existing identity.

SQLite specifies that exclusive transactions prevent other connections from
reading in non-WAL modes; WAL does not give that additional read exclusion.
This is why the lease database and artifact WAL transactions are separate.
[SQLite transaction documentation](https://www.sqlite.org/lang_transaction.html)
[SQLite synchronous pragma](https://www.sqlite.org/pragma.html#pragma_synchronous)

Hold the lease through initialization, execution, terminal validation, promotion
and cleanup. Close the artifact connection before releasing the lease. Retain
the lease file after release so every process locks the same file identity;
never unlink and replace a lease another process may have open. No global,
cross-catalog application mutex spans disk I/O or the lifetime of a Backtest.
The per-catalog initialization mutex described in §2.1 is released when
`initializeCatalog` completes, before staging recovery and backtest work.

Lease sidecars therefore remain as small tombstones after a Result is purged.
This intentional per-result metadata growth avoids an unlink/recreate race that
could split concurrent processes across different file identities; automatic
lease-file garbage collection is outside this repair.

Lifecycle mutations and recovery use the same per-ID ownership protocol. Valid
legacy terminal artifacts in Drafts/Results/Trash can obtain operational lease
metadata without changing canonical bytes. This exception does not apply to
legacy Staging. Busy mutations return a structured error and change nothing.

## 4. Retention before visibility

Initialization order is: validate configuration/Strategy, obtain a unique ID
and lease, acquire its distinct immutable segment references, revalidate exact
selection while pinned, then create Staging and return the writer. Invalid
configuration still creates no staged/draft/saved artifact.

The same pin-before-visibility rule applies to import: validate the source,
allocate a fresh Result ID and lease, acquire and revalidate its referenced
segments, then copy/rewrite the imported artifact in Staging and promote it.
Neither import nor recovery may expose a Draft/Result/Trash entry before its
references are held. Existing terminal file contents remain canonically
unchanged when only their location or operational lease metadata changes.

Reuse `SegmentRetentionStore::acquire`, which validates content hashes and
coordinates references with `BEGIN IMMEDIATE`. Keep pin ownership under the
same Result ID through Staging, Drafts, Results and Trash. Ordinary Save and
rename neither release nor change those references.

Managed catalog, open, and lifecycle operations require the embedded Result ID
to match the requested filename identity. A mismatch is unavailable and cannot
be mutated; import remains the explicit operation that creates a fresh ID.
Catalog scans skip symbolic links and entries whose status cannot be inspected;
directory iteration failures return a typed error instead of interrupting the
request without a completion.

Recoverable files become visible only after their references are confirmed.
Recovery must not move a file and then attempt its first acquisition. A failed
pin or exact-selection check exposes no artifact and changes no existing run.
Undo newly acquired initialization pins only while the lease is held and after
proving this attempt never made an artifact visible. Crash-orphaned pin/lease
metadata is conservatively retained and reported, not automatically collected
from a guessed absence of ownership. Safe orphan reclamation is outside this
repair; bounded retention is preferable to deleting possibly referenced data.

Lock order is per-result lease, then a short retention transaction, then artifact
transactions. Do not hold a retention transaction while waiting for another
lease or processing an Engine bar. Cancellation/failure never unpins a visible
recoverable prefix. Existing explicit Discard/Purge remains the release seam.

## 5. Recorded Engine execution

Add a proposed `BacktestExecution::startRecorded(BacktestRequest,
const results::ResultStore &, const results::RunDescriptor &)` factory returning
the existing fallible unique execution owner. Validate Strategy and exact bars
before creating its writer. Recording mode is fixed at construction; callers
use the existing `advance` seam and cannot accidentally choose an unrecorded
step for a recorded execution. The existing `start` remains in-memory only.

The recorded owner holds its writer and committed-record count. Each `advance`
uses the same existing Engine transition, then persists only the new bar batch:
initial warnings where applicable, orders, fills, costs and the last post-bar
portfolio checkpoint, with unchanged sequence numbers and timestamps. Commit
the complete batch in one artifact transaction before exposing that bar's
progress or allowing the next bar to execute. Never rewrite the cumulative
timeline per bar or copy all preceding records to obtain the new batch.

The append must commit before `advance()` reports success or emits a progress
snapshot to Bindings/Frontend. If the append fails, the recorded execution
becomes permanently terminal. It must not expose the uncommitted bar's fills,
records or portfolio checkpoint, must not step the Engine again, and must not
retry that transition. Discard the uncommitted in-memory presentation delta and
report the last known committed checkpoint plus the storage error; the mutable
Engine state is no longer resumable. Release the artifact connection before
the lease. On the next store open, SQLite recovery and prefix validation
determine whether an ambiguous commit actually reached disk; application code
never retries an uncertain append and risks duplicate canonical events.

If persistence fails, stop this execution and expose the last committed
financial state with a storage error. No retry re-executes a bar, Strategy
observation, fill or order. Do not label the uncommitted bar processed or
present its trades. Release resources safely; recovery determines the actual
SQLite-committed prefix if the process died between commit and acknowledgment.

Add a proposed `finalizeRecorded()` seam for the owned writer. Both existing
`runBacktestAndRecord` overloads must share this recorded transition, including
the synchronous borrowed-writer compatibility overload whose borrow cannot
escape the call. Existing `finalizeAndRecord(writer)` remains supported and
must not append already committed records twice.

Terminal-only canonical records and terminal metadata/summary/hash must commit
atomically. Propose a four-argument `ResultWriter::finalizeDraft` overload taking
the terminal record tail, while retaining the existing three-argument seam.
Its transaction inserts the tail and finalizes together; a crash cannot leave
a Running container with a separately committed incomplete terminal tail.
Summary eligibility and fixed-point values remain unchanged.

The artifact remains WAL with full synchronization. SQLite's durability relies
on working filesystem/device synchronization; this design does not promise
protection from storage that lies about flushing.
[SQLite synchronous documentation](https://www.sqlite.org/pragma.html#pragma_synchronous)

## 6. Recovery and explicit publication

Only inspect a modern writer-Staging artifact after acquiring and validating its lease.
SQLite first resolves any unfinished transaction through its normal journal
protocol; do not copy, truncate or delete its WAL/journal sidecars manually.
[SQLite locking and recovery](https://www.sqlite.org/lockingv3.html)

If a Staging artifact has no lease file, treat it as legacy-unleased before
opening its SQLite payload: leave the file byte-identical in Staging, do not
attempt to claim it, and attach a persistent recovery notice. If a lease file is
busy, skip the artifact without reading it and do not report corruption. If a
lease is available but its metadata, artifact, data references or committed
prefix is invalid, preserve all files/references and report a notice; do not
quarantine or move the artifact automatically.

Apply the same rule to legacy `.discarding.bteresult` and `.purging.bteresult`
removal sidecars: without a lease, preserve and report them rather than guessing
whether the old removal had released pins. New discard/purge operations acquire
the lease before creating a removal sidecar and hold it through file removal and
the retention transaction. This preserves the old artifact/reference state on
every recoverable failure boundary.

A valid Running artifact has either no canonical records or a complete
chronological prefix ending in the last post-bar portfolio checkpoint. Validate
all records, exact data and pins. A zero-bar prefix becomes an empty Interrupted
Draft. A nonempty prefix preserves every complete recorded bar/fill/cost and
becomes an Interrupted Draft with no eligible final summary. Do not synthesize
future bars, fills, portfolio checkpoints or terminal liquidation.

Unexpected trailing records, invalid metadata/hash/schema or unavailable data
fail closed: preserve the artifact and its references, report the reason and
do not expose it as a trusted replay. Do not infer a complete bar from a fill
alone. Valid already-terminal staging preserves its status; reopening never
turns an Interrupted or Failed run into Completed.

Promotion validates, closes and uses the existing same-filesystem no-clobber
transition while holding ownership. Keep references intact if promotion or
catalog refresh fails; a later recovery must be idempotent. Drafts stay outside
Saved Results until explicit Save. Save/Save & Replay retains the same ID and
never reruns Engine. Recovery does not automatically publish.

## 7. Notices and module seam changes

Propose an immutable `results::ResultRecoveryNotice` value with Result ID,
typed reason and English diagnostic, plus a read-only
`ResultStore::recoveryNotices()` accessor. Notices describe artifacts preserved
for legacy-unleased staging, invalid lease/prefix/data or initialization-orphan
metadata. An expected busy live writer is skipped, not presented as corrupt.

Storage-root/catalog initialization errors still fail `ResultStore::open()`;
an individual preserved Staging or orphan-lease artifact must not prevent valid
Saved Results/Drafts from being listed. Cancellation still propagates. Preserve
the existing `ResultStore::list*()` signatures; Bindings bundle the selected
catalog entries and a copy of the immutable notices from that same opened store
into a value-owned `ResultCatalogSnapshot` for queued UI delivery.

For orphan detection, compare valid lease IDs against the four artifact
directories and query whether the retention database still has references for
that Result ID. A lease that is busy is an active initialization and is skipped.
An unlocked lease with retained references but no artifact produces an
`orphanedInitialization` notice and remains untouched. An unlocked, valid
tombstone with no references is expected after purge and produces no warning.
No orphan path automatically releases references or unlinks the lease file.

Because Core currently has no contention code, add
`core::ErrorCode::resourceBusy` so a mutation that cannot acquire a Result lease
can tell the caller to retry rather than mislabel contention as corruption or
an internal failure. Notices use their own typed reasons
(`legacyUnleased`, `invalidLease`, `invalidPrefix`, `missingReferences`, and
`orphanedInitialization`); English UI text comes from those notices, not from
parsing free-form error messages.

Both Result-library and Replay catalog callers display a non-destructive
English warning without hiding other valid results. Draft/catalog callers also
receive the notices when they list interrupted drafts. This changes typed
Bindings request result aliases and requires explicit tests at each caller; it
does not break the existing ResultStore list APIs.

Do not put SQLite types into public headers, let Frontend inspect Staging paths,
or introduce a second execution/accounting authority. A private concrete RAII
lease is shared by writer/recovery/lifecycle operations, not a hypothetical
polymorphic lock interface with one implementation.

### 7.1 Rebuildable validated-summary index

`Catalog.sqlite3` may retain a rebuildable `validated_artifacts` summary index
to reduce repeated SQLite parsing during Results, Drafts, and Trash scans. An
entry is written only after the `.bteresult` has passed SQLite integrity,
filename identity, canonical-record/hash, and exact immutable-selection
validation. It contains the raw artifact SHA-256, the display summary, the
canonical selection identity, verified Strategy ID, universe/symbols,
timeframe, UTC run range, and integrity digests for the cached fields. The
metadata-bearing index representation uses digest version 2.

Each list scan computes the current artifact SHA-256 and accepts cached summary
fields only when that digest matches a previously validated entry and the
selection still validates against its published snapshot. Missing or invalid
index entries fall back to full artifact validation; failures never produce an
available summary. A successful full validation rebuilds the cache only when
the artifact digest is stable across the validation. When an existing catalog
index lacks the metadata columns, initialization adds empty columns; those old
entries fail the version-2 integrity check and are rebuilt after full
validation. Authoritative Result
opens and lifecycle actions always validate SQLite integrity, all canonical
records, the canonical hash, and referenced data rather than relying on the
summary index. The index has no authority over retention, publication, or
canonical result identity and may be deleted and regenerated at any time.
Legacy index-column migration acquires an immediate SQLite write transaction
before inspecting the schema, so concurrent application starts serialize and
recheck the columns before applying changes. Moving a Result to Trash or
purging it removes its `results` and `validated_artifacts` rows together in one
transaction; a removed summary entry is not retained as stale scan metadata.

The 100-artifact acceptance fixture measures list p95, full-validation count,
snapshot segment reads, and exact-open latency. Cached summaries do not bypass
selection validation or make Pending, corrupt, stale, or replaced artifacts
appear verified.

## 8. Required evidence before acceptance

- Real two-process tests: a live writer remains untouched by another store open;
  termination releases ownership and one recovery retains exactly committed
  bars. Competing recoveries/mutations do not clobber or release each other's pins.
- Legacy unleased Staging, including empty and partially written files, stays
  byte-identical in place and produces a notice; no PID/time-based takeover.
- A crash before/after initialization pinning, each bar commit, terminal commit,
  close and no-clobber promotion never exposes an unpinned or partial bar.
- Import pinning failure leaves no visible imported Result; successful import
  retains every referenced segment before promotion. Recovery with a missing
  pin preserves Staging and reports a notice without releasing any reference.
- Failed append/commit stops before the next Strategy evaluation, keeps prior
  records/financial state, and creates no duplicate fills after recovery/Save.
- Zero-bar interruption, one-bar prefix, multiple Buy/Sell bars, cancellation,
  invalid tail, missing data, alias paths and repeated recovery are covered.
- Uninterrupted recorded Batch/Paced executions match literal canonical records
  and the unchanged schema-2 hash; pacing/leases/notices do not enter hashing.
- English notices are exercised through actual Results/Replay widgets, including
  a valid saved result beside preserved legacy Staging. No delete button is
  offered as automatic remediation.
- Measure recorded 23,777-bar execution and recovery without cumulative O(n²)
  work; include full tests, non-fast Quality, applicable ASan/TSan and all new
  process tests on the exact submission. Mechanical green is not final UX proof.

Use isolated temporary stores and explicitly owned child processes for crash
tests. No user result, market-data directory, existing stash or application is
deleted or terminated as a test fixture.

## 9. Implementation and acceptance status

The implementation includes child-process tests for live-writer isolation,
zero/one/multiple committed bars, alias paths, and recovery after process
death, plus Results/Engine/Bindings/UI fault and lifecycle tests. Native
application use covers Save, Save & Replay, relaunch, Results lifecycle, and
long-range Hourly/Daily presentation. Automated fault tests cover recovery and
preservation paths.

## 10. Simulated Trading schema 4

**Status:** Implemented limited slice; automated and manual acceptance evidence
is recorded in §9 and the Simulated Trading implementation commits. The supported
scope and exclusions are listed in the product spec. Multi-symbol and
non-hourly execution remain outside this implementation.

Simulated Trading uses Result schema 4. Schemas 2 and 3 retain their current
tables, validators, canonical hash frames, saved files, and migration behavior.
Schema 4 is not inferred from a schema-2/3 artifact and those schemas are never
rewritten in place.

Schema 4 retains the shared Result metadata, source-selection, data-span,
capability, and summary tables. It adds:

```sql
CREATE TABLE manual_session(canonical_json TEXT NOT NULL);
CREATE TABLE manual_records(
  sequence INTEGER PRIMARY KEY,
  record_type TEXT NOT NULL,
  timestamp_ms INTEGER NOT NULL,
  canonical_json TEXT NOT NULL
);
CREATE TABLE manual_request_outcomes(
  request_id TEXT PRIMARY KEY,
  payload_hash TEXT NOT NULL,
  first_sequence INTEGER NOT NULL,
  last_sequence INTEGER NOT NULL
);
```

`manual_session` contains one canonical JSON object declaring `modeVersion`,
`startMode` (`selectedDate` or `randomDayBlind`), resolved start bar index and
UTC timestamp, initial capital in microdollars, execution timeframe, price and
numeric policy versions, and pinned source coverage. The shared run descriptor
identifies the one symbol and immutable Data Selection. `manual_records` is the
only functional event stream for schema 4; schema-2/3 canonical rows are not
duplicated.

Each event is canonical JSON with an exact `recordType` discriminator. V1 event
types and required values are:

New sessions use mode version 2, which adds short selling. Readers continue to
accept mode version 1 records created by the long-only implementation. Short
entry actions use `sellShortShares` or `sellShortCashPercent`. A
negative position and negative market value represent an open short, and its
open basis is recorded as a negative amount. Cover fills use the buy side.
Existing long-session records and hash domains remain unchanged.

| Type | Required values |
|---|---|
| `action` | Stable accepted-action ordinal, source and effective bar indexes, action kind, requested side/quantity or percent, and optional protection prices. |
| `order` | Stable order ID, revision, optional OCO group and replaced-order IDs, role, side, order type, quantity, activation bar index, status, and terminal/cancel reason. |
| `fill` | Stable fill and order IDs, source bar index and timestamp, side, whole-share quantity, fixed-point execution price, notional, fee, slippage attribution, and execution reason. |
| `portfolio` | Source bar index and timestamp, cash, position, open basis, mark, market value, equity, realized and unrealized P&L, total P&L, and return in fixed-point units. |
| `warning` | Source bar index and timestamp, stable warning code, and display text. |
| `terminal` | Terminal reason (`UserEnded`, `DataExhausted`, `Interrupted`, `Canceled`, or `Failed`) and final committed bar index. |

Fixed-point amounts are decimal JSON strings. Bar indexes, ordinals, and
revisions are nonnegative JSON integers no greater than 2^53−1. Optional IDs
and price levels are explicit `null` values. Readers reject unknown keys,
missing required keys, noncanonical JSON, unsupported record types, invalid
enums or numbers, broken cross-record links, duplicate IDs/revisions, invalid
state transitions, and out-of-order sequence or bar indexes.
`manual_request_outcomes` is durable operational deduplication data excluded
from canonical identity.

### 10.1 Canonical hash

Schema 4 uses domain bytes `BTE-MANUAL-TRADING-RESULT`, followed by one zero
byte. Tagged frames use the existing Results encoding: one ASCII tag, an
unsigned 64-bit big-endian payload length, and the payload bytes.

1. `h`: canonical JSON with schema version 4, mode version, start mode,
   resolved start index and timestamp, execution timeframe, initial capital,
   numeric and cost policies, universe, run range, complete immutable Data
   Selection identity, and ordered segment spans.
2. `s`: the canonical JSON stored in `manual_session`.
3. `m`: each `manual_records` payload in contiguous sequence order.
4. `t`: terminal status, terminal reason, and final fixed-point summary.

Result ID, display name, wall-clock times, file paths, request IDs, UI layout,
indicator visibility and settings, playback speed, blind reveal consent, and
SQLite page bytes are excluded. Actual UTC timestamps and the resolved blind
start are included. Different random draws resolving to the same functional
session therefore produce the same canonical identity.

### 10.2 Transaction and recovery boundaries

Pin source segments before Staging becomes visible. The initial transaction
stores the session descriptor and starting portfolio checkpoint. Every
accepted action commits the action and all resulting order revisions atomically
before acknowledgement. Every bar transition commits its fills, order
outcomes, warnings, and exactly one portfolio checkpoint atomically before the
execution cursor is acknowledged. Terminal finalization records the final
reason and summary and changes `running` to a terminal status.

Recovery validates SQLite integrity, schema, session descriptor, record
sequence, event order, order/fill links, checkpoint arithmetic, referenced
segments, and the committed canonical prefix. A transaction tail without a
commit is rolled back by SQLite. A validated running Staging artifact becomes
an `Interrupted` draft at its last committed checkpoint; when durable actions
or order revisions follow that checkpoint, recovery preserves them as pending,
repeats the last committed portfolio state, and appends the terminal record.
It never becomes Completed and is never resumed. Invalid or missing references
use the existing quarantine and recovery-notice policy.

An ambiguous write failure stops execution and reports the last acknowledged
checkpoint. The client does not retry with a new request ID. Reusing a
committed request ID with an identical payload returns its known outcome; a
conflicting payload is rejected. Request IDs and payload hashes are operational
data and do not affect the Result hash.

Explicit Save publishes the same validated Result ID without rerunning Engine.
Save failure leaves the recoverable draft and pins intact. Discard is explicit
and releases pins only after validated artifact removal. Saved review reads the
committed prefix and never starts Engine.

### 10.3 Review routing and blind presentation

Schema 4 routes to Simulated Trading's read-only Sessions review. Generic Backtest
Replay rejects schema 4 before rendering. Shared Results rows may show a
Simulated Trading type label, but blind rows do not expose absolute timestamps, raw event
JSON, source ranges, or unmasked tooltips. Review constructs candles only from
the committed prefix and pinned spans.

Blind masking applies to chart axes, crosshair, hover details, accessibility,
orders, fills, closed trades, equity rows, status and error text, catalog
metadata, window title, and copy/export paths. It remains after restart.
Terminal blind sessions may be revealed only after explicit confirmation.
Reveal metadata stays outside the canonical Result hash. Missing or invalid
reveal metadata means dates remain hidden. Engine and canonical Results retain
actual UTC timestamps in every mode.

Tests preserve schema-2/3 golden hashes while covering schema-4 round trips,
unknown versions, malformed canonical JSON, event ordering, order revision and
OCO links, fixed-point arithmetic, cross-speed hashes, request deduplication,
transaction failure boundaries, crash recovery, missing data, explicit
publication, blind-route guards, and read-only review without Engine.
