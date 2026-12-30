# Important Decisions

This is the project's single living record of design decisions that still
constrain current or approved implementation-ready work. Detailed behavior and
delivery status belong to the owning specifications; Git history preserves
obsolete chronology.

## Entry contract

Each retained decision contains only its current constraint, rationale,
important rejected alternatives, consequences, and owning specification.

## When an entry is required

Use the repository `grilling` workflow to resolve every ambiguous product,
compatibility, retention, or specification choice with the maintainer before
implementation.

Add or update an entry only when all three tests pass:

1. **Hard to reverse:** the choice materially constrains future work and would
   have a meaningful cost to change.
2. **Surprising without context:** a future contributor could not reliably
   infer the rationale from the owning spec and implementation.
3. **Real trade-off:** more than one reasonable answer existed and the rejected
   alternatives remain important to understand.

Apply these tests especially to dependency, cross-module public API, strategy
API, immutable snapshot, merge-gate, and module-graph changes. An implemented
merge-gate change always requires an entry. For another listed category that
does not pass all three tests, explain why an entry is unnecessary in the PR.

## Living decision documentation

**Current decision.** Maintain this one living document instead of a numbered,
append-only decision archive. Update a decision in place with its owning spec,
remove it when it stops constraining the project, and retain no superseded or
deprecated record solely for history.

**Why.** A small AI-heavy team needs durable rationale, but an append-only
archive accumulated stale authority, cross-reference churn, and contradictory
supersession metadata. One concise current record makes the applicable
constraint discoverable without treating archaeology as specification.

**Important rejected alternatives.** Issue or PR discussion alone was rejected
because the resolved rationale becomes difficult to discover. Code comments
were rejected because they do not own cross-module choices and disappear during
refactors. A numbered append-only archive was rejected because it preserves
obsolete documents as active reading material.

**Consequences.** Contributors must resolve ambiguity before implementation,
keep this record and the owning spec synchronized, and use Git history when
historical chronology is actually needed.

**Owning specification.**
[`Docs/Governance/AGENTS.md`](../Governance/AGENTS.md) §5.

## C++ and Qt desktop boundary

**Current decision.** Build the cross-platform desktop application in C++20
with Qt 6 Widgets, using CMake as build authority. Qt Charts remains a
development-only implementation; distribution uses a project-owned `QPainter`
chart behind `IChartView`. Backend modules remain plain C++ and Qt-independent;
Bindings translates backend values into Qt-facing view models.

**Why.** The application needs one Windows/macOS/Linux codebase, a performant
engine, mature desktop packaging, and backend tests that do not instantiate Qt.

**Important rejected alternatives.** Electron/Tauri was rejected because it
adds a web runtime and IPC around a C++ engine. QML was rejected because a
form-heavy application would add another language and theming surface.
Distributing Qt Charts under GPL/commercial terms and adding another third-party
chart dependency were rejected because they conflict with the intended
Apache-2.0 distribution or add another maintenance surface.

**Consequences.** Qt stays outside Core, Data, Strategy, Indicators, Engine,
Metrics, and Results. Qt Charts must not enter the Apache-2.0 distribution.
Chart implementations remain behind an interface so replacement does not force
an engine redesign.

**Owning specification.** [`Architecture.md`](../Specs/Architecture.md),
[`FrontendQt.md`](../Specs/FrontendQt.md), and
[`BuildDistribution.md`](../Specs/BuildDistribution.md).

## Engine and release-data authority

**Current decision.** The project-owned C++ engine alone owns chronology,
orders, fills, portfolio accounting, margin, metrics, and durable results for
Backtest and discretionary Simulated Trading. Simulated Trading is a paced execution
mode of that engine, not a second implementation in Frontend or Replay.
Selectable Conditions compile to a typed C++ plan; Python Script Strategies run
as trusted local code in an isolated worker and submit commands to the same
engine when the pinned managed runtime is available. Release execution reads an
immutable versioned snapshot,
uses checked fixed-point accounting, exposes `bte::core::Result<T>` at fallible
public C++ seams, and persists one transactional SQLite `.bteresult` container
whose deterministic identity is its canonical functional records and hash.
Public raw-CSV refresh pull requests may publish only when limited to extracted
CSV files, their `SourceManifest.btesource`, `StockData/Symbols.txt` when
needed, and related documentation-only publication-policy changes. Their
evidence must record the repository owner's redistribution-rights attestation
for each included derived dataset and the exact SourceManifest SHA-256. These
pull requests must not include application code, product packages or release
artifacts, or split data. Public product releases remain blocked until
redistribution rights, a verified redistribution-cleared split manifest, and
the exact snapshot hashes are recorded.

Explicit `yahooRegularSession` local research is a separate, limited contract:
only complete `(yahoo, ohlcv-1h, regular, unknown)` identity is accepted. A
hash-bound readable snapshot warning and a persisted Result warning preserve
unknown adjustment basis, unverified split coverage, best-effort or unavailable events, and
no automatic split adjustment. Missing comprehensive split evidence does not
block this honestly labeled mode. Relabeling Yahoo as raw and automatically
applying a second split adjustment were rejected because either can manufacture
false economic meaning. Older Yahoo manifests without the warning remain
rejected. Simulated Trading (schema 4) explicitly rejects `yahooRegularSession`
snapshots rather than recording sessions without the Yahoo research warning.
This exception does not remove public data-release gates.

**Why.** One execution authority prevents semantic drift between authoring
modes and makes replay reproducible. Immutable data and content-addressed
references keep stored results portable without duplicating OHLCV. Fixed-point
values make accounting and persistence deterministic across platforms.
Separating narrowly scoped raw CSV maintenance from product release also lets
validated source history be updated independently; the owner attestation and
source-manifest hash keep each public CSV update rights-reviewed and
byte-identifiable.

**Important rejected alternatives.** Embedding a second Python backtest engine
or the former Lua runtime was rejected because execution semantics would split.
Reading mutable DuckDB state in the release application was rejected because a
saved run could not identify immutable input. Copying all bars into every
result was rejected because it duplicates retained data. Treating physical
SQLite bytes as the determinism contract was rejected because storage layout is
non-functional. Blocking every eligible raw CSV refresh until split metadata
exists was rejected because a narrowly scoped update distributes no split data
and claims no split-adjusted bars; extending that exception to application or
release artifacts was rejected because those require product-release evidence.
Omitting owner rights attestation or source hashes was rejected because the
public data still requires traceable rights and bytes.

**Consequences.** DuckDB and DataFetcher serve local user-owned research data;
release execution still uses separately prepared immutable data.
Python isolation protects application stability but is not a security sandbox.
Existing floating-point bars remain an incremental baseline. The former legacy
JSON replay summaries were removed rather than retained as a competing result
contract. A public product release stays blocked until rights, a verified
redistribution-cleared split manifest, and snapshot hashes are recorded. The
narrow raw CSV refresh exception follows the owner-attestation and source-hash
evidence described above. The local user-owned updater is separate from the public release-data pipeline.

Seven-column extracted CSVs use a hash-bound `SourceManifest.btesource` sidecar
to state each file's source timeframe. `GetFromDb.py` writes a sorted V1
declaration for the exact CSV bytes and the snapshot builder verifies it before
accepting a selected file. The established seven-column payload stays intact;
the explicit `schemaName` format remains supported among trailing metadata
columns, including the exporter's optional `source` and `ingestedAt` fields.
Inferring timeframe from a filename or a default was rejected because
it could silently interpret daily rows as hourly. The manifest validates build
provenance; content-addressed snapshot segments remain the runtime identity.

**Owning specification.** [`Overview.md`](../Specs/Overview.md),
[`Architecture.md`](../Specs/Architecture.md),
[`BackendCore.md`](../Specs/BackendCore.md),
[`DataLayer.md`](../Specs/DataLayer.md),
[`StrategyAuthoring.md`](../Specs/StrategyAuthoring.md),
[`EngineReplayPnL.md`](../Specs/EngineReplayPnL.md), and
[`BuildDistribution.md`](../Specs/BuildDistribution.md).

## Canonical result storage and lifecycle

**Current decision.** Results is a backend module depending only on Core, Data,
and SQLite. Each run receives an opaque per-run `ResultId` independent of its
functional content and is persisted as one schema-versioned SQLite
`.bteresult`. Its `canonicalResultHash` is SHA-256 over explicitly framed,
stably ordered functional identity and canonical records; Result ID, wall-clock
times, paths, catalog order, pacing, and SQLite physical bytes are excluded.
The container stores run and data-selection identities, ordered segment spans,
canonical records, terminal state, eligible summaries, and a validated
schema-invariant capability declaration, but references retained immutable
OHLCV segments instead of copying bars. Schema-invariant capability metadata is
not a per-run functional hash input.

Implemented result schema 2 uses domain bytes `BTE-CANONICAL-RESULT` plus a
zero byte, then tagged frames consisting of one ASCII tag, an unsigned 64-bit
big-endian payload length, and the payload. Integers are eight-byte signed
two's-complement big-endian payloads; an absent optional integer is a zero-byte
payload and a present value is eight bytes. The exact tags, included fields,
enum integers, and universe/span/record ordering are normative in
[`EngineReplayPnL.md` §8.1](../Specs/EngineReplayPnL.md#81-implemented-schema-2-canonical-hash-framing).
Changing any framing or inclusion rule requires a new schema version and an
explained deterministic-fixture update; old bytes are never reinterpreted.

The accepted publication policy records recoverable execution drafts outside
the active saved catalog. **Save Result** validates and publishes the same run;
**Save & Replay** additionally opens its exact ID. These operations are
idempotent and never rerun Engine. This limited policy is implemented;
unsaved drafts survive restart until explicit Save or Discard, and starting a
new run preserves the previous draft instead of replacing it.

Writes use foreign keys, WAL, full synchronization, explicit record-batch
transactions, terminal finalization, WAL checkpoint, close, read-only reopen,
integrity/schema/hash validation, and same-filesystem no-clobber promotion from
Staging to Drafts and then from Drafts to Results on explicit Save. Restart
recovery may retain a validated Interrupted diagnostic as a draft or quarantine
untrustworthy staging. Promoted results can move to Trash and restore; purge
releases segment references transactionally. Catalog state is rebuildable from
validated artifacts. Imports and migrations create newly validated copies and
never rewrite their source. SQLite is private to Results and is pinned to
version 3.53.4 through the root `vcpkg.json` manifest and registry baseline
`9e593bb18ea69cc5095e012465dcd675a822ed0d`; CMake also requires that exact
version and refuses host/system discovery without vcpkg manifest provenance.
CI and the documented local setup use the same manifest and toolchain.

**Why.** Stable functional framing makes deterministic replay portable without
pretending SQLite page layout is canonical. One independently portable artifact
supports validation, seeking, import, recovery, and user-visible lifecycle,
while retained content-addressed segments avoid duplicating market data.

**Important rejected alternatives.** JSON was rejected because it would need a
second ad-hoc protocol for integer encoding, ordering, indexing, and recovery.
One application-wide result database was rejected because artifacts must be
portable and independently promotable. Copying OHLCV into every result was
rejected because it duplicates immutable data. Treating abandoned staging as
Completed was rejected because a crash cannot establish terminal engine
semantics. Comparing physical SQLite bytes was rejected because page and
journal layout are non-functional.

Explicit publication was chosen to give the user control over which runs enter
Results without sacrificing execution-time recovery. Keeping automatic catalog
publication with navigation-only buttons labelled Save was rejected because
those buttons would not perform the promised storage transition. Deferring all
recording until Save was rejected because a crash would discard the execution
timeline. Cross-process SQLite leases, retention before visibility, committed
bar batches, and committed-prefix recovery complete the durability contract.
Legacy staging without lease metadata remains intact with a warning; opening a
store must not infer that such a writer is dead or automatically clear its
artifact. These guarantees are implemented and covered by automated
process/fault tests. The detailed transaction and compatibility design is in
[ResultPersistenceSafetyDesign.md](../Specs/ResultPersistenceSafetyDesign.md).
Canonical schema/hash compatibility and the explicit Save gate remain
unchanged.

**Consequences.** Public Results APIs expose typed identities, records, and
lifecycle operations rather than SQLite handles. Promotion and recovery require
more work than writing one file, but incomplete or corrupt artifacts cannot
masquerade as completed runs. Readers reject unknown schema, framing, numeric,
source-timeframe, or aggregation-policy versions and never fall back to mutable
data.

**Owning specification.** [`Architecture.md`](../Specs/Architecture.md),
[`DataLayer.md`](../Specs/DataLayer.md), and
[`EngineReplayPnL.md`](../Specs/EngineReplayPnL.md).

## Simulated Trading execution and result identity

**Current decision.** Historical Simulated Trading advances the same C++ Engine
execution and fixed-point accounting used by Backtest. It records its own
ordered user actions, versioned orders, protective-order groups, fills,
portfolio checkpoints, terminal reason, and immutable source references in a
new major `.bteresult` schema. Released schema 2 and schema 3 records, readers,
and canonical hashes remain unchanged. The chart is a masked projection of the
committed execution prefix. Blind-mode reveal consent and presentation
preferences are outside canonical identity. A single app-wide execution slot
serializes Simulated Trading and Backtest.

**Why.** Simulated orders and amendments need durable identities, activation
positions, replace/cancel links, and account checkpoints that existing result
schemas do not encode. Recording only screenshots or UI state would not
reproduce or audit fills. Reusing Engine keeps market chronology, protection
priority, fixed-point accounting, and fees consistent. Masking the UI lets
practice sessions avoid revealing absolute dates while canonical records keep
the real source timestamps.

**Important rejected alternatives.** Executing fills in Frontend or a second
simulation engine was rejected because it would duplicate order chronology and
accounting. Reinterpreting schemas 2 or 3 was rejected because their canonical
hash framing is frozen. Exposing blind sessions through an ordinary timestamp
rendering path was rejected because catalog or replay navigation could reveal
the answer without user consent.

**Consequences.** Schema 4's exact fields, framing, validation, recovery, and
compatibility contract is defined in the Result Persistence Safety Design §10.
Existing readers must continue accepting schemas 2 and 3 under their original
validators. End-to-end tests must cover committed-prefix recovery, cross-speed
determinism, and every presentation path that can reveal blind timestamps.
Public release remains subject to the existing immutable-data rights and
split-manifest gates.

**Owning specification.** [`Architecture.md`](../Specs/Architecture.md),
[`FrontendQt.md`](../Specs/FrontendQt.md),
[`BacktestReplayProduct.md`](../Specs/BacktestReplayProduct.md),
[`EngineReplayPnL.md`](../Specs/EngineReplayPnL.md), and
[`ResultPersistenceSafetyDesign.md`](../Specs/ResultPersistenceSafetyDesign.md).

## Published snapshot retention

**Current decision.** Every published Release Snapshot retains all of its
segments independently of Result references until that snapshot is explicitly
removed. Historical Result reads validate the persisted spans rather than
requiring unrelated segments to remain available.

**Why.** A snapshot selected for a new Backtest must not become unusable when
an unrelated Result is purged, while existing Results retain their exact data.

**Important rejected alternatives.** Retaining only Result-pinned segments
breaks future use of a published snapshot. Retaining only one active snapshot
would require a durable active-snapshot switch and could invalidate other
published snapshots without an explicit removal.

**Consequences.** Published snapshots consume storage until explicitly
removed. Snapshot publication and Result retention must coordinate so that
segment reclamation cannot race publication; legacy published snapshots need
the same protection.

**Owning specification.** [`DataLayer.md`](../Specs/DataLayer.md).

## Extract generation publication

**Current decision.** A request with any zero-row symbol publishes nothing
and exits unsuccessfully. Successful extraction publishes a complete staged
directory and its manifest as one generation.

**Why.** A partial refresh or an empty alias must not invalidate the prior
release input or silently remove a symbol.

**Important rejected alternatives.** Publishing nonempty symbols while
deleting zero-row outputs would change the data generation despite a failing
exit status. Replacing CSV files one by one permits a crash to leave their
manifest inconsistent.

**Consequences.** Replacing an existing generation requires an atomic
directory exchange on the host filesystem; hosts without that capability must
fail without changing the current generation.

**Owning specification.** [`DataLayer.md`](../Specs/DataLayer.md).

## Agent authority and repository layout

**Current decision.** `.agents/skills` is the only project-skill directory.
Root `AGENTS.md` points to the canonical governance playbook, and a host adapter
may exist only as a thin import/pointer that does not redefine policy. All
non-negotiable rules live in governance and are mechanically enforced where
practical. Project-owned directories and file stems use PascalCase; documented
external-tool names, entrypoints, `UnitTest_<Thing>` names, and domain-data
identifiers are narrow exceptions. Unit tests live under
`Tests/Unit/<Module>/`.

**Why.** A single skill source prevents host copies from drifting, while thin
adapters preserve discovery on hosts that do not load the common entry point.
Central hard rules cannot depend on optional skill activation. Predictable path
and test layout makes repository concepts easier to find and audit.

**Important rejected alternatives.** Removing every host adapter was rejected
because discovery is not uniform. Duplicating or symlinking skills per host was
rejected because copies drift and Windows symlink behavior varies. Leaving hard
rules only in task-triggered skills was rejected because activation can be
missed. Documenting path conventions without enforcement was rejected because
the full-tree checker can prevent regressions.

**Consequences.** Adapters stay deliberately small, skills may explain but
never weaken governance, and contextual design judgments remain reviewer work.
The standards checker owns the mechanical path and test-layout rules and keeps
only explicit conventional-name exceptions.
The root `vcpkg.json` is an exact external-tool filename exception; nested
copies and arbitrary lowercase JSON names remain subject to the path gate.

**Owning specification.**
[`Docs/Governance/AGENTS.md`](../Governance/AGENTS.md) and
[`CiDevFlow.md`](../Specs/CiDevFlow.md).

## Incremental strategy and engine seams

**Current decision.** Add executable behavior as narrow vertical slices behind
backend seams. The compatibility starter Backtest remains a limited
function-shaped engine operation rather than a speculative general hierarchy.
Selectable Conditions are a validated typed plan owned by Strategy, use
chronology-safe Indicators, and produce signals that only Engine can turn into
next-actual-bar orders. Frontend and Bindings remain presentation adapters.

**Why.** A complete horizontal engine design would create many unexercised
interfaces before a usable path exists. Putting policy in Qt, Bindings, or
Engine would duplicate authoring semantics and violate module ownership. A
typed plan can serve the UI now and later support persistence and equivalence
tests.

**Important rejected alternatives.** Implementing the complete engine before a
page was rejected because feedback would be delayed. Executing trades in the
view model or Replay was rejected because presentation would own chronology and
accounting. Adding a general strategy hierarchy for one starter behavior was
rejected because it had no second real caller. Generating Python for condition
execution was rejected because the typed C++ plan is authoritative.

**Consequences.** The current starter and long-only condition paths remain
explicitly limited and regression-tested. New abstractions must arrive with a
real second caller or adapter and complete contract tests. Indicator warm-up
never fabricates values, and a signal cannot fill on the bar that produced it.

The implemented Task 17 prior-close condition and Task 18 historical conditions
use CSV-derived **UTC data days**, not official exchange sessions.
Each UTC date with actual immutable source rows counts once; its last close uses
all rows in the selected snapshot profile. `vendorExtendedHours` includes
extended-hours rows, while `yahooRegularSession` contains regular-session rows
only. Task 17 reads one last close strictly before the current UTC date from the
same immutable snapshot as the selected bars. The
positive-magnitude Down/Up comparisons are inclusive, missing history does not
match, and the pre-range reference never becomes an executed or replayed bar.
Legacy Strategy plans keep v1 hash framing, Task 17 plans use v2, and plans
containing Task 18 sources use v3 framing including lookback periods. N-day gain
uses the close exactly N available data dates earlier (30 by default); the
one-month extrema and breakout choices use the previous 21 completed data
dates, excluding the current date. Extrema thresholds use positive magnitudes
and inclusive comparisons; breakouts are strict and persistent per K bar. This
aligns historical predicates with the existing UTC Daily Replay and available
source data. Requiring an entitled official daily series or inferring a
regular-session close was rejected for this local path. The UI discloses the
CSV/UTC convention, and future exchange-session semantics must receive a
distinct versioned identity rather than silently changing existing plans.

**Owning specification.** [`Architecture.md`](../Specs/Architecture.md),
[`StrategyAuthoring.md`](../Specs/StrategyAuthoring.md),
[`Indicators.md`](../Specs/Indicators.md), and
[`EngineReplayPnL.md`](../Specs/EngineReplayPnL.md).

## Python Strategy boundary and runtime profile

**Current decision.** Python strategies are trusted local command producers
behind the same project-owned C++ Engine and Strategy seam as Selectable
Conditions. Bindings creates one fresh `PythonWorkerStrategy` per execution;
the adapter uses `ManagedWorkerProcess` to own the worker process, dedicated
anonymous pipes, application-owned read-only shared memory, parent-enforced
startup/hook deadlines, cancellation, and cleanup. The Engine owns chronology,
C++ SMA, commands, fills, accounting, records, and replay. The first Python
milestone supports one symbol, hourly actual bars, whole-share long market
entry and full-position close, bounded read-only history, and the basic
editor/`.py` workflow; it does not introduce a Strategy library or Debug Run.

The macOS profile is pinned to CPython 3.14.9 from Astral
`python-build-standalone` release `20261021`, plus project-owned `stockbt`,
NumPy 2.5.4, pandas 3.0.6, python-dateutil 2.9.0.post0, six 1.17.0, and
tzdata 2026.5. Exact artifact SHA-256 values and notices are owned by
[`BuildDistribution.md`](../Specs/BuildDistribution.md). The selected
standalone build and package licenses are permissive, subject to checking the
exact bundled component notices and SPDX SBOM before any release. Python
Strategy is available initially on macOS 14+ Apple Silicon only. Runtime
profiles are immutable and app-managed; system Python, `pip install`,
network resolution, and arbitrary packages are not allowed.

Worker envelopes and schema-3 canonical objects use RFC 8785 bytes. Core owns
the project canonical JSON parser and serializer shared by the worker protocol
and Result hash frames. C++ parses JSON with the pinned vcpkg `nlohmann/json`
3.12.0 port revision 2; worker fixtures must prove the Python serializer emits
the same bytes. `nlohmann/json` is not treated as an RFC 8785 serializer.

Result schema 3 preserves exact source and canonical parameters, API and
template versions, runtime identity, seed, numeric policy, immutable data
selection, canonical events, and structured diagnostics under a new hash
framing. Schema 2 remains frozen and readable under its current framing. A
schema-2 upgrade creates a new validated copy without changing the source or
inventing absent runtime provenance. Three-run reproducibility evidence is
stored separately from finalized Result hashes and can label a run verified
only when all three sequential fresh-worker results complete with the same
functional identity and canonical hash.

**Why.** A fresh child process contains Python crashes and protects UI and
Engine responsiveness without giving Python authority over trading. Immutable
inputs, locked dependencies, parent deadlines, and versioned provenance let
the project compare actual execution results while allowing Replay to remain
independent of Python availability. A limited first order surface keeps the
language API aligned with the Engine behavior that exists today. Pinning the
transitive packages and timezone database prevents runtime resolution and
host timezone data from silently changing strategy behavior.

**Important rejected alternatives.** Embedding CPython in the App or Engine
was rejected because interpreter hangs, crashes, and global runtime state
would share the UI/Engine lifetime. A third-party backtest engine was rejected
because it would duplicate chronology and accounting. System Python and
runtime package installation were rejected because machines would execute
different code and dependencies. Reinterpreting schema-2 bytes under new
hash rules or migrating them in place was rejected because stored identity
must remain trustworthy. Automatically publishing three verification runs
was rejected because verification is evidence, not a user save decision.

**Consequences.** Every Python-facing public behavior needs positive,
negative, and boundary tests at the Strategy, process, Result, and UI seams.
The release must retain all dependency notices and an SPDX SBOM; any unknown
or disallowed bundled license blocks packaging. Linux and Windows must keep
Python Strategy unavailable until their own managed runtime and process
acceptance pass. A profile change creates a new runtime identity. Result
Replay never loads Python, and schema-2 artifacts remain independently
readable after an explicit copy migration.

**Owning specification.** [`Architecture.md`](../Specs/Architecture.md),
[`StrategyAuthoring.md`](../Specs/StrategyAuthoring.md),
[`EngineReplayPnL.md`](../Specs/EngineReplayPnL.md),
[`BacktestReplayProduct.md`](../Specs/BacktestReplayProduct.md),
[`FrontendQt.md`](../Specs/FrontendQt.md),
[`BuildDistribution.md`](../Specs/BuildDistribution.md), and
[`Dependencies.md`](Dependencies.md).

## Layered merge-blocking quality gates

**Current decision.** Every submitted revision must pass the full-tree project
standards audit, all registered tests, complete-project clang-tidy/cppcheck/
IWYU/scan-build analysis, separate ASan/UBSan/LSan and TSan jobs, and 98 percent
changed-line plus 90 percent changed-branch coverage. On macOS, the merge gate
also repeats `ManagedWorkerProcessTest.reportsSpawnSetupFailuresAndReleasesEveryDescriptor`
three times after the full CTest suite to catch intermittent process setup
failures. The application test matrix uses explicit Ubuntu 22.04 and 24.04
x64, macOS 15 arm64, Windows Server 2025 x64 and Windows 11 ARM64 hosted
runners. The Windows 11 runner executes x64 binaries under emulation.
Every platform must build with warnings as errors and pass registered tests.
The Ubuntu, macOS and Windows Server platforms each export the same verified
synthetic Selectable Conditions Result and retained Data Segments. Each
replay-only consumer must reopen every producer artifact and validate the
frozen canonical hash and replay assertions.
Failure, cancellation, skipped required jobs, and missing or invalid exchanged
artifacts cannot satisfy the aggregate. For issue #90, the approved development
acceptance combines Windows 11 ARM64 x64 emulation and native Windows Server
x64 testing. Native Windows 11 x64 desktop verification remains a release
acceptance requirement. `RunQuality.sh` is the matching local entry point. The CI coverage job
uses its Clang source-based profile and report pipeline on the supported macOS
arm64 target, with verified locked managed Python runtime artifacts so
successful Python Strategy paths are measured. Changed-line and branch
thresholds remain the same as the local quality workflow. Both changed-code
gates use the resolved merge base of the requested base and submitted head,
then compare that merge-base tree with the head tree (`base...head`). The
workflow passes the resolved commit to both diff-cover and the changed-branch
checker. The aggregate check is named `Merge gate (all required checks)` for
pull requests and `Post-merge verification` for pushes, so post-merge results
remain visible without being mistaken for a pre-merge decision. External actions use immutable commit SHAs, checkout credentials are not
persisted, and coverage dependencies use an exact hash-locked closure
(`Output/QualityVenv` / `quality-venv`), isolated from DataFetcher test
dependencies (`Output/DataFetcherTestVenv` / `datafetcher-test-venv`).
Generated reports stay untracked and CI publishes per-commit evidence.

The line-hit merge removes a gcovr noncode record only when a readable source
and LLVM DA records for that file establish that the line is not compiler-mapped,
the line starts with `//` or an exact conditional-directive token (`#if`,
`#ifdef`, `#ifndef`, `#elif`, `#else`, `#endif`), and the record has no branch or
decision evidence. Files containing `R"`, `/*`, or a trailing backslash retain
all records to avoid ambiguous multiline lexical context. Physical source line
numbers use newline splitting. Missing evidence, macro definitions, executable
lines, compiler-mapped zero-hit lines, and excluded records are preserved. The
98/90 percent thresholds and all branch/decision data remain unchanged.
LLVM-mapped executable lines missing from gcovr are added with their actual
compiler hit counts, including zero hits; an omitted source record must not
remove changed executable code from the coverage denominator.

**Why.** A diff-only standards check can hide existing violations, while
changed-unit analysis cannot prove the submitted toolchain still accepts the
whole project. Diff coverage measures the behavior introduced by a change
without redistributing historic test debt. Independent analyzers, sanitizers,
and line-oriented rules catch different defect classes; no one layer can claim
semantic completeness.

The merge-base range keeps line and branch denominators aligned on ancestor,
diverged, and same-tree histories. A two-tip tree comparison was rejected
because independently created commits can produce identical trees while the
submitted head still contains changed lines relative to their shared ancestor.

gcovr can introduce uncovered pseudo-lines while converting LLVM source-based
profiles, including comments and conditional directives that LLVM does not map
to executable source. Requiring both compiler and unambiguous source evidence
prevents those records from distorting the changed-line denominator.

**Important rejected alternatives.** A standards suppression baseline was
rejected because the correctable tree can remain fully compliant. Whole-project
coverage thresholds were rejected because they obscure the submitted change.
Changed-only or weekly-only static analysis was rejected because a green PR
would lack whole-project evidence. Mutable action tags, persisted checkout
credentials, and unhashed dependency resolution were rejected as avoidable
supply-chain exposure. Committed generated reports were rejected because they
can be stale and create merge noise. Treating regular expressions as proof of
design, performance, or ownership was rejected because those judgments require
AST/runtime evidence and review.

A compile-only Windows job and comparing physical SQLite file hashes were
rejected because they cannot demonstrate the persisted functional contract or
replay compatibility. Windows Server alone omits the Windows 11 desktop OS.
Windows 11 ARM64 emulation exercises x64 application binaries on the desktop
OS, while native Server x64 testing covers the processor architecture.
Neither establishes native Windows 11 x64 release acceptance.

Blanket removal of zero-hit or compiler-unmapped records was rejected because
it could hide executable code or decision evidence. Inferring multiline C++
lexical context from a line prefix was rejected because raw strings, block
comments, and continuations can make that prefix misleading; ambiguous files
retain the original records instead.

**Consequences.** Tightening a direct rule requires cleaning the complete
baseline and adding focused checker tests. Quality jobs add build time and tool
pin maintenance. GPL cppcheck remains CI/developer-only and is not distributed
with the application. Gate changes require an approved update to this entry,
the owning specification, focused tests, and review.

**Owning specification.** [`CiDevFlow.md`](../Specs/CiDevFlow.md).

## Strategy draft cross-instance conflicts

**Current decision.** Strategy draft saves compare the current file with the
version loaded or last saved by that window while holding a cross-process
write lock. If another instance has changed the file, the stale window refuses
to overwrite it and retains its in-memory edits. Unchanged saves do not rotate
the previous valid generation.

**Why.** A draft is the user's only recoverable local Strategy work. A stale
window must not silently erase a newer draft or replace its distinct recovery
copy.

**Important rejected alternatives.** Last-writer-wins was rejected because a
save from an inactive window can destroy newer work. An automatic merge was
rejected because source and parameter edits have no reliable conflict-free
merge semantics. A save-time overwrite prompt was rejected because autosave
cannot safely wait for a modal choice and should preserve the current window's
edits without silently changing disk state.

**Consequences.** After a detected conflict, the visible file remains the
newer disk draft and the stale window keeps its edits for copying or later
reconciliation. The user must reopen the current draft before saving a new
generation. The previous valid generation changes only after a conflict-free
save.

**Owning specification.** [`StrategyAuthoring.md`](../Specs/StrategyAuthoring.md).

## Canonical documentation boundaries

**Current decision.** `Tools/DocumentationPolicy.json` is the exact allowlist
of approved documentation paths, grouped by owner, purpose, and canonical
index. `CheckProjectStandards.py` compares every documentation addition, edit,
or move destination with the inventory from the PR base branch. Deletions are
allowed. For the initial rollout only, the submitted inventory is intersected
with paths that already exist on the target branch, so the rollout can update
existing documents but cannot add new ones. Register a new path or category in
a separate maintainer-reviewed change, merge it, and add the document in a
later PR. A registry edit in a PR cannot authorize an otherwise unregistered
document added or edited by that same PR.

**Why.** Issue-resolution plans and temporary design notes are useful while
work is active, but keeping each one as a tracked file scatters the durable
record and makes obsolete drafts appear authoritative. The owning specification
and the living decision record provide stable locations for lasting behavior
and rationale.

**Important rejected alternatives.** Broad directory or suffix globs were
rejected because they allow arbitrary documents within a category. Allowing a
PR to register and add its own document was rejected because it removes an
independent review point. Keeping completed issue plans was rejected because
they duplicate or outlive canonical specifications.

**Consequences.** Temporary plans stay in issue/PR discussion or ignored local
workspace. Durable outcomes are folded into the owning specification and, for
hard-to-reverse cross-project choices, this living record. A new category
requires a canonical index and a separate maintainer-reviewed inventory update.
Repository branch-protection and reviewer settings are External / unverified;
the standards gate enforces path registration and separation, while GitHub
review settings must enforce the maintainer-review requirement.

**Owning specification.** [`CiDevFlow.md`](../Specs/CiDevFlow.md) and
[`Docs/Governance/AGENTS.md`](../Governance/AGENTS.md).

## Developer-only dual-track Yahoo Market Monitor boundary

**Current decision.** Keep the hybrid Yahoo market monitor (WebSocket tick
preview plus HTTP OHLCV polling defaulting to `1h` with optional `1m` via
`DataFetcher/YahooDualTrackMonitor.py`) strictly isolated as a macOS/POSIX
developer research tool surfaced through the standalone **Market Monitor** Qt
tab. The tab launches only an explicitly configured external Python
executable over a single UI-thread `QProcess` after manual user action, parses
bounded `schema_version: 1` JSON lines (carrying `bar_interval` and sanitized
allowlisted error codes), never uses the bundled strategy Python
runtime, never falls back to system Python, and never writes DuckDB,
`StockData/Extracted`, Backtest, or Simulated Trading state.

**Why.** Dual-track WSS preview plus hourly (`1h`) HTTP polling aligns with the
`ohlcv-1h` research pipeline, avoids Yahoo's ~16-minute `1m` chart gap (while
keeping `1m` selectable under collapsible Developer Settings), and lets
developers inspect provider observations without conflating unofficial Yahoo
WebSocket ticks with authoritative OHLCV or introducing network access,
provider credentials, or unverified Yahoo data into the Engine or release
runtime.

**Important rejected alternatives.** Writing WebSocket preview quotes directly
into `TradingTab`, DuckDB, or the bundled strategy runtime was rejected because
quotes do not supply verified OHLCV. The separately owned local updater below
uses conservative minute aggregation and explicit source identity instead. Using `YahooMinuteBars.py` polling alone without WSS preview was
rejected after maintainer review selected the hybrid preview-plus-HTTP pattern.

**Consequences.** **Market Monitor** stays visibly warning-labeled, manual-only,
and disabled on Windows. WSS events declare `is_final_ohlcv: false` and HTTP
bars keep `interval_provenance: "unknown"` and `null` for `yfinance`-imputed
zero volumes. Per-symbol HTTP failures report partial health instead of
overwriting the global status badge as exhausted. Live Yahoo probing remains
gated on established authorization.

**Owning specification.** [`FrontendQt.md`](../Specs/FrontendQt.md) §2.6,
[`DataLayer.md`](../Specs/DataLayer.md) §2, and
[`Architecture.md`](../Specs/Architecture.md) §2.

## Local market updates and mixed research snapshots

**Current decision.** The local desktop app starts a single background updater
for the user-owned DuckDB and schedules another attempt hourly while it runs.
It preserves existing Databento rows and requests only absent UTC-hour windows.
Yahoo minute observations are aggregated only when all 60 distinct minutes have
valid prices and nonzero, known volume; open or incomplete hours remain
unverified. The local updater records unverified intervals and historical
coverage, including periods outside Yahoo's recent-minute window. WebSocket
quotes remain preview-only. Backtest and Simulated Trading use immutable mixed
snapshots, with each row's provider encoded in its content-addressed segment;
active sessions retain their original selection. Yahoo adjustment and volume
basis, market closure and split coverage remain unverified and are displayed.
Existing provider data is never silently replaced by the fallback.

**Why.** A mutable local store enables incremental acquisition without repeated
retrieval of stored bars. Immutable per-run versions preserve reproducibility
while background updates continue. A provider tag and explicit uncertainty keep
fallback data from masquerading as Databento or verified exchange data.

**Important rejected alternatives.** Directly reading a changing database while
a run executes would allow its inputs to change. Re-labeling Yahoo's native
half-hour-aligned bars as UTC-hour bars would overlap Databento windows. Inferring
missing minutes, closing prices, volume, market calendars or split adjustment
would manufacture data. Treating a latest timestamp as proof of complete
historical coverage would hide old gaps.

**Consequences.** The local Python updater and its dependencies are separately
configured from the managed Strategy runtime. Historical ranges outside the
provider's minute window remain unverified; users must not infer that absent
hours are trading gaps. The single-writer process records failures and can be
stopped without changing existing bars. Snapshot adoption waits for the active
execution slot. This local research path does not relax public redistribution,
corporate-action, or release-snapshot requirements.

**Owning specification.** [`DataLayer.md`](../Specs/DataLayer.md),
[`Architecture.md`](../Specs/Architecture.md),
[`FrontendQt.md`](../Specs/FrontendQt.md), and
[`BacktestReplayProduct.md`](../Specs/BacktestReplayProduct.md).

## Maintenance rules

- Update the applicable entry in place with its owning specification.
- Remove an entry when it no longer constrains the project.
- Keep dependency version and license facts in
  [`Dependencies.md`](Dependencies.md).
- Do not create numbered, append-only, superseded, or deprecated decision
  records.
