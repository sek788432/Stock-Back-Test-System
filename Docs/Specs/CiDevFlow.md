# CI and Development Flow

## 1. Status and authority

This spec separates policy from mechanical enforcement:

- **Implemented / merge-blocking:** present in `.github/workflows/ci.yml` and
  required by its aggregate `merge-gate` job.
- **Implemented / local:** present in the repository but not required by the
  workflow aggregate.
- **Planned / not merge-blocking:** required target state whose tool or workflow
  does not yet exist.
- **External / unverified:** a GitHub repository setting that cannot be proven
  from the checked-out files.

A requirement does not become merge-blocking merely because this spec describes
it. It becomes merge-blocking only when the submitted workflow runs it and the
aggregate gate depends on it.

## 2. Implemented merge-blocking workflow

The repository currently has one workflow:
[`../../.github/workflows/ci.yml`](../../.github/workflows/ci.yml). It runs on
pull requests, pushes to `main`, a weekly schedule, and manual dispatch.

| Workflow job | Verified behavior | Status |
| --- | --- | --- |
| `all-tests` | Sets up Python 3.12, installs the pinned `DataFetcher/requirements.txt` packages in a venv, then installs Qt 6.9 with Qt Charts; configures and builds the `qt-dev` preset with that venv interpreter, tests, and compiler warnings as errors on Ubuntu 22.04/24.04 x64 and macOS 15 arm64, then executes the registered CTest suite including the app startup smoke and canonical exchange fixture. The macOS spawn failure regression is repeated three times. | Implemented / merge-blocking |
| `windows-tests` | Configures and builds the same Qt targets with warnings as errors using MSVC 2026 x64, the `qt-dev-windows` preset with the Visual Studio 18 2026 generator override, and `x64-windows` vcpkg triplet; executes the registered CTest suite in Release on Windows Server 2025 x64. | Implemented / merge-blocking; Windows 11 desktop acceptance remains separate |
| `windows-11-emulation` | Builds x64 application and test binaries on the hosted Windows 11 ARM64 runner, verifies the application PE architecture, and runs the registered CTest suite under x64 emulation. Checks test inventory and platform-specific skips, then uploads host and test evidence. | Supplementary / not required by the aggregate |
| `canonical-exchange` | Each platform builds a replay-only consumer and reopens every producer's synthetic `.bteresult` and retained Data Segments, validates the frozen canonical hash and persisted replay, and fails if any artifact or assertion is missing. | Implemented / merge-blocking |
| `project-standards` | Runs `Tools/CheckProjectStandards.py --full-tree --clang-format` against the submitted Git revision on Ubuntu, including repository policy, module-direction, suppression, and formatting checks. | Implemented / merge-blocking |
| `static-analysis` | Configures the complete Qt source tree with Clang 18 and stronger warnings, then runs clang-tidy (including selected `misc-*` checks), cppcheck, IWYU, and scan-build across every project translation unit on every event. Analyzer findings fail the job; scan-build reports are uploaded. | Implemented / merge-blocking |
| `sanitizers` | Builds and runs every registered non-Qt CTest test with Clang 18 in separate ASan/UBSan/LSan and TSan matrix entries. Any sanitizer report fails the job. | Implemented / merge-blocking |
| `coverage` | Builds and runs all registered tests with Clang coverage on macOS arm64, including verified locked managed Python runtime artifacts; requires 98% changed-line coverage and 90% changed-branch coverage; uploads gcovr reports. | Implemented / merge-blocking |
| `merge-gate` | Requires successful platform test and canonical exchange jobs, project standards, static analysis, both sanitizer entries, and changed-code coverage. Failed, cancelled, or skipped required jobs cannot satisfy the aggregate. Its pull-request display name remains `Merge gate (all required checks)`; pushes use `Post-merge verification`. | Implemented / merge-blocking |

The required pull-request check remains the merge blocker. The main-branch push
run reports the same aggregate checks as `Post-merge verification`, making
post-merge failures visible as follow-up evidence without changing the already
completed merge decision.

The hosted Windows Server 2025 x64 runner supplies native Windows development
evidence. The supported Windows 11 x64 desktop baseline requires additional
verification on that operating system. The macOS 15 arm64 hosted runner
supplies evidence within the macOS 14+ support range; macOS 14 baseline and
native GUI acceptance remain separate verification requirements. Headless Qt
tests use the existing `offscreen` platform plugin. Standard CTest execution
has a 600-second per-test timeout and rejects zero discovered tests. On Windows,
the result replay suite allows 1,200 seconds for the full suite and 600 seconds
per Qt test function to accommodate native file I/O in the clustered-fill replay.

The Windows 11 ARM64 job provides additional desktop OS evidence for x64
binaries running under emulation. Its tests do not establish native
Windows 11 x64 hardware acceptance. The full Windows Server x64 suite and the
existing aggregate requirements remain in force.

Tests for Unix shell entry points, Unix compiler coverage probes, POSIX
directory-mode permission failures, and the POSIX managed-worker process
implementation report explicit platform-specific skips on Windows. Managed
Python profile-dependent tests and Release-only performance samples retain
their existing applicability conditions. Native Windows result-store and
application workflows remain in the registered suite. Windows test environments
must allow creation of symbolic links for filesystem corruption regressions.

The Windows and existing platform test jobs upload commit-identified runner
information, the CMake configuration cache, available CTest JUnit and log
files, the discovered CTest inventory, and configure diagnostics even when a
test fails. `Tools/CheckPlatformTestReport.py` checks the inventory against the
JUnit report, requires representative application and lifecycle tests, and
rejects unrecognized CTest, Qt, and Python skips. The Unix developer scripts
and the Windows preset can run the same registered test inventory locally.

The workflow does **not** currently require DataFetcher pytest, mutation
testing, ruff, Clazy, CodeQL, a custom Clang AST policy plugin, or a determinism
comparison for all planned engine behavior.

Every external action is pinned to a full commit SHA, checkout credentials are
not persisted into the repository configuration, and coverage dependencies are
installed from the hash-locked `Tools/CoverageRequirements.txt`. Release labels
remain beside action SHAs as review and dependency-update metadata; labels are
not executable references.

Each C++ build job verifies vcpkg registry revision
`9e593bb18ea69cc5095e012465dcd675a822ed0d`, installs the root
[`vcpkg.json`](../../vcpkg.json) in manifest mode, and configures with its
toolchain. The manifest pins SQLite 3.53.4 through that immutable baseline;
CMake separately requires the exact version and rejects configuration without
vcpkg manifest provenance. The same setup is documented in
[`BUILD.md`](../BUILD.md#pinned-sqlite-setup).

Whether GitHub branch protection requires the aggregate status, signed commits,
reviews, or linear history is **External / unverified**. Those settings must be
checked in GitHub; repository files alone cannot prove them.

### 2.1 Changed-code coverage range

The local changed-line and changed-branch gates use the same explicit Git
range: resolve `git merge-base <base> <head>`, then compare that commit with
`<head>` (the `base...head` review range). `RunQuality.sh` passes the resolved
merge-base commit to both diff-cover and `CheckDiffBranchCoverage.py`; the
branch checker also resolves the merge base when invoked directly. This keeps
the changed-line set and changed-decision denominator aligned for ancestor,
diverged, and same-tree histories. The submitted head must remain the checked
out `HEAD`, and the quality workflow requires a clean tree.

## 3. Implemented project-standards check

[`../../Tools/CheckProjectStandards.py`](../../Tools/CheckProjectStandards.py)
is a line-oriented repository checker. In full-tree mode it inspects tracked
UTF-8 files from the exact `--head` commit and skips binary files.

It currently checks:

- trailing whitespace;
- path conventions, including the exact root `vcpkg.json` external-tool
  filename exception (nested or arbitrary lowercase JSON files are rejected);
- banned modern-style C++ spellings, including `using namespace std`, raw
  allocation/deallocation, C arrays, recognized built-in C-style casts,
  unscoped enums, `NULL`, `typedef`, `goto`, function-like macros, and selected
  C string/output functions; the exact `main(int, char*[])` entrypoint ABI is
  the only checked C-array exception;
- banned ownership and concurrency spellings, including `std::auto_ptr`,
  `std::thread`, `pthread_create`, manual `lock()`/`unlock()`, detached threads,
  `volatile`, and `std::vector<bool>`;
- `#pragma once` in every project-owned C++ header below `Src/`;
- direct `Bte/<Module>/...` include directions against the implemented module
  dependency map;
- narrow clang-tidy suppressions that name exact checks and end in `: reason`;
- clang-format 18 drift across every project-owned C++ source/header blob when
  `--clang-format` is supplied in full-tree mode;
- task comments in source/configuration that lack `ISSUE-NNN`;
- literal/identical assertion patterns that its regular expressions recognize;
- registration of tracked `UnitTest_*.cpp` and `UnitTest_*.py` files in CMake;
- a registered unit-test file for each newly introduced top-level source
  module;
- exact documentation-path enforcement against
  [`../../Tools/DocumentationPolicy.json`](../../Tools/DocumentationPolicy.json).

The documentation policy classifies files below `Docs/` and `.agents/`,
recognized authored-document suffixes (`.md`, `.markdown`, `.rst`, `.adoc`,
`.html`, `.htm`, `.pdf`, `.docx`, `.rtf`, and `.txt`), extensionless files,
the root `LICENSE`, and GitHub issue-template files as documentation. Explicit
non-documentation names and paths take precedence in every directory. They
include repository dotfiles, common build/config filenames, toolchain version
files such as `.nvmrc` and `.tool-versions`, and the existing data/dependency
text files `StockData/Symbols.txt`, `DataFetcher/requirements.txt`, and
`Tools/CoverageRequirements.txt`.
The manifest is an exact allowlist of approved paths grouped by owner, purpose,
and canonical index; globs, duplicate paths, and missing indexes are invalid.
The checker validates the submitted manifest on every run and rejects a missing
or invalid policy so a change cannot leave later PRs without an authoritative
allowlist.

For a PR, the checker reads the manifest from `--base`. Added, modified, and
moved documentation paths must already be listed there; a path added to the
manifest in the same PR cannot authorize its own addition or edit. Deletions
are allowed so obsolete documents can be removed. During the initial rollout,
when the target branch has no manifest, the checker uses the submitted
manifest intersected with paths already present on the target branch. This
permits edits to the explicit existing-document inventory but cannot authorize
new documentation in the rollout PR. The rule is reported as `DOC002` and is
merge-blocking through the existing `project-standards` job and `merge-gate`.

To add a permanent document or category, first submit a separate maintainer-
reviewed registration change that updates the exact inventory and canonical
index. Add the document in a later PR after the registration has merged.
Temporary plans stay in issue/PR discussion or ignored local workspace, and
durable behavior is recorded in its owning specification. GitHub branch-
protection and reviewer requirements remain External / unverified.

The five `cpp-*` skill families have the following enforcement boundary:

| Skill | Direct project-standards coverage | Other required evidence |
| --- | --- | --- |
| `cpp-modern-style` | Banned spellings, C arrays/casts, scoped enums, function macros, `#pragma once`, and path conventions. | clang-tidy enforces naming and syntax-aware modernize rules; API suitability remains reviewable. |
| `cpp-oop-design` | Module/test layout, direct include direction, and path conventions. | Compiler/analyzer jobs enforce dependency-visible correctness; responsibility, abstraction depth, and pattern choice require review. |
| `cpp-performance` | Unconditionally forbidden spellings such as `std::vector<bool>`. | clang-tidy/cppcheck enforce syntax-aware performance findings; hot-path relevance and benchmark evidence require review. |
| `cpp-static-analysis` | Direct textual rules, suppression hygiene, and clang-format 18. | The required `static-analysis` job runs clang-tidy, cppcheck, IWYU, and scan-build over all translation units. |
| `cpp-thread-safety` | Raw allocation, manual locks, detached/legacy threads, pthread creation, `volatile`, and legacy ownership types. | Concurrency analyzers plus separate ASan/UBSan/LSan and TSan test jobs are merge-blocking. |

The checker masks C++ comments and literals before matching these token rules.
The enforcement split is recorded by the
[living quality-gate decision](../Decisions/ImportantDecisions.md#layered-merge-blocking-quality-gates).
It does not parse C++ or Python semantics, prove public-behavior coverage,
identify every ownership or OOP design mistake, establish that an operation is
in a hot path, find every empty or mock-only test, or replace compilation,
analyzer, runtime, benchmark, and reviewer evidence. Its own Python unit tests
are registered in CTest as `bte_project_standards_tests`.

For two committed revisions, run:

```bash
python3 Tools/CheckProjectStandards.py \
  --full-tree --clang-format --base <base-revision> --head <head-revision>
```

The `--full-tree` form requires `--head`; it does not audit uncommitted files.
Use ordinary diff review for the working tree, then run the command against the
resulting commit.

## 4. Required testing contract

Every affected public behavior requires unit tests in all three categories:

- **Positive:** valid input produces the specified result and side effects.
- **Negative:** invalid input or an unavailable operation produces the specified
  error and no forbidden side effect.
- **Boundary:** values at and immediately around each meaningful limit produce
  the specified result.

Public behavior means an observable contract exposed through a public C++ or
Python API, UI action, command interface, persisted format, or generated
artifact. It does not mean that every private helper needs a separate test.
One focused test may cover multiple categories if its assertions prove each
category. If a behavior has no meaningful negative or boundary case, the PR
must state the concrete reason.

In addition:

- Every bug fix requires a regression test that fails under the previous
  implementation and passes with the fix.
- Every intentional public-behavior change requires a regression test that
  captures the old-versus-new contract.
- IPC, immutable snapshot generation, and `.bteresult` persistence require
  contract/integration tests in addition to unit tests.
- Tests must exercise production behavior and contain meaningful assertions.
  Literal truths, tautologies, empty tests, silently disabled tests, and tests
  that only prove a mock's configured behavior are invalid even when the
  current checker does not detect them.

These are project requirements today. Full mechanical parity enforcement is
Planned / not merge-blocking until the corresponding tools exist.

## 5. Functional determinism contract

Identical immutable inputs must produce identical canonical functional records
and the same `canonicalResultHash`.

Input identity includes at least the engine version, runtime profile, strategy
artifact and API version, normalized run configuration, numeric/rounding policy,
and immutable market-snapshot identifiers and hashes.

Canonical functional records include orders, cancellations, fills, trades,
positions, portfolio/equity state, P&L, fees, strategy-relevant indicator
snapshots, margin and corporate-action events, warnings, and strategy logs.
Their canonical serialization must define field encoding and record order rather
than depend on container iteration order.

The following are non-functional and excluded from canonical comparison:

- SQLite page layout and transaction metadata;
- the raw bytes of a `.bteresult` container;
- local paths and installation directories;
- wall-clock creation time and UI state.
- Batch/Paced Backtest delays and K-line Replay presentation state.

An intentional semantic change must include a regression test and explain the
new canonical expectation. The registered `bte_canonical_exchange` test runs the
synthetic sparse multi-fill Selectable Conditions fixture against a frozen
functional-record oracle and canonical hash, exports the finalized Result with
its retained segments, and reopens it through a consumer linked to Replay and
Results without Engine or Strategy dependencies. CI transfers these artifacts
to the platform consumers. Broader canonical fixture comparison remains
planned until the corresponding product behavior exists.

Batch and Paced Backtest execution must compare equal under this contract.
K-line Replay is verified separately to read and present persisted records
without invoking Strategy hooks, Python, indicator scheduling, order evaluation,
or fill creation.

## 6. Planned checks — not yet enforced

The following work is explicitly unimplemented:

- Native Windows 11 x64 desktop baseline verification.
- DataFetcher pytest execution.
- Semantic anti-cheat analysis.
- Public-behavior parity, including positive/negative/boundary parity.
- Mutation testing.
- ruff-format enforcement.
- ruff analysis.
- Clazy analysis for Qt-specific correctness and performance findings.
- CodeQL analysis and a custom Clang AST policy plugin.
- Canonical functional-result fixture comparison for the remaining engine scope.
- Independent SPDX format/content compliance verification and release review
  for generated managed-runtime SBOMs. The runtime builder validates the
  allowed license declarations, collects notices, and emits an SPDX SBOM.
- Full managed-runtime integration tests for Python protocol, startup/hook
  deadlines, cancellation, process-tree cleanup, and shared-memory lifetime on
  macOS 14+ Apple Silicon. The coverage job verifies the runtime artifacts and
  runs the profile-backed module-load, GUI save/replay, and app-bundle tests;
  the remaining lifecycle suite still uses the host test interpreter and
  synthetic fixtures. Windows/Linux must prove the feature is
  unavailable without a system-Python fallback until their own profiles are
  accepted.
- Repository-verifiable reviewer and branch-protection policy checks.

Implement planned checks incrementally. Each implementation must include tests
for the checker, update this status table in the same PR, and make the aggregate
job depend on the new job before the check may be called merge-blocking.

No threshold, exemption file, report artifact, or tool command should be
documented as current until that exact mechanism exists in the tree.

## 7. Local verification

Bootstrap and export the pinned `VCPKG_ROOT` from
[`BUILD.md`](../BUILD.md#pinned-sqlite-setup) before these commands. There is no
host/system SQLite fallback.

The local commands matching the implemented C++/Qt workflow are:

```bash
cmake --preset qt-dev -DBTE_BUILD_TESTS=ON -DCMAKE_COMPILE_WARNING_AS_ERROR=ON
cmake --build --preset qt-dev --parallel
ctest --preset qt-dev --no-tests=error
```

The two merge-blocking sanitizer configurations are also available locally:

```bash
cmake --preset dev-sanitize
cmake --build --preset dev-sanitize --parallel
ctest --preset dev-sanitize --no-tests=error

cmake --preset dev-tsan
cmake --build --preset dev-tsan --parallel
ctest --preset dev-tsan --no-tests=error
```

The sanitizer presets are Implemented / merge-blocking. No repository
pre-commit configuration or changed-test runner currently exists.

The complete local quality entry point is:

```bash
./RunQuality.sh --base <base-revision> --head HEAD
```

It runs the complete-project analyzer and coverage commands below, including the
same 98% changed-line and 90% changed-branch thresholds. Its `--fast` option
skips whole-tree scan-build for iteration, but the complete default workflow is
required before pushing applicable C++ changes or requesting CI. Generated
reports are written below `Output/` and are not checked in. On its first run,
the command installs missing analyzer packages through Homebrew on macOS or
`apt` on Ubuntu, selects LLVM 18 to match CI, and creates
`Output/QualityVenv` from the hash-locked coverage requirements. It invokes
that environment directly; activation and manual `PATH` changes are
unnecessary.

The merge-blocking analyzer commands for every workflow event are:

```bash
CC=clang-18 CXX=clang++-18 cmake --preset analysis -DBTE_BUILD_QT_APP=ON
cmake --build --preset analysis --parallel
python3 Tools/RunStaticAnalysis.py clang-tidy
python3 Tools/RunStaticAnalysis.py cppcheck
python3 Tools/RunStaticAnalysis.py iwyu
scan-build-18 --use-analyzer=/usr/bin/clang-18 cmake -S . -B Output/scan-build -DBTE_BUILD_TESTS=OFF -DBTE_BUILD_QT_APP=ON
scan-build-18 --use-analyzer=/usr/bin/clang-18 --status-bugs --keep-empty -o Output/scan-build-reports cmake --build Output/scan-build --parallel
```

The analysis build materializes Qt-generated translation units referenced by
the compilation database before cppcheck loads that database. All events omit
diff arguments, so every analyzer covers all project translation units. The
static-analysis job has a 60-minute timeout to allow all four analyzers to
finish on slower runners; a timeout still fails the aggregate check.

CI pins clang/clang-format/clang-tidy/clang-tools and the Clang runtime
`1:18.1.3-1ubuntu1`, cppcheck
`2.13.0-2ubuntu3`, and IWYU `8.21-1build2` on Ubuntu 24.04. The complete Python
coverage dependency closure—including gcovr `8.7`, diff-cover `10.0.0`, Jinja2
`3.1.6`, and MarkupSafe `3.0.3`—and artifact hashes are recorded in
`Tools/CoverageRequirements.txt`; direct requirements remain in
`Tools/CoverageRequirements.in`.

The CI merge-blocking coverage job runs on the supported macOS arm64 target,
downloads and verifies the locked managed Python runtime artifacts, then uses
LLVM 18 and the hash-locked Python coverage tools. `RunQuality.sh` configures
the coverage build with those artifacts when verification succeeds and applies
the same local gates. When the managed profile is enabled, it builds
`bte_python_runtime_profile` by itself before starting parallel C++ compilation,
so the profile's import verification does not compete with the coverage build.

On macOS arm64, prepare the verified runtime artifacts first when the
managed Python runtime tests should be included. `RunQuality.sh` skips that
optional coverage when the cache is unavailable. The script owns build setup,
per-process profile collection, report generation, and both changed-code
thresholds; use it instead of invoking gcovr directly.

```bash
python3 Tools/BuildPythonRuntime.py \
  --download-artifacts \
  --artifacts-dir Output/PythonRuntimeArtifacts
python3 Tools/BuildPythonRuntime.py \
  --verify-artifacts \
  --artifacts-dir Output/PythonRuntimeArtifacts
VCPKG_ROOT="$PWD/Output/Vcpkg" ./RunQuality.sh \
  --coverage-only \
  --base origin/main \
  --head HEAD
```

The CI coverage job uses Clang source-based instrumentation
(`-fprofile-instr-generate` and
`-fcoverage-mapping`) so gcovr receives source-mapped decision counts. The
local `RunQuality.sh` workflow gathers one profile per process, lists the
instrumented test binaries for gcovr, and applies the same changed-line and
changed-decision thresholds. It merges the process profiles into one indexed
aggregate and gives gcovr a single `.profraw` alias for branch and decision
export, avoiding a repeated export for every test process. For line coverage,
it also exports LLVM LCOV counts and merges compiler-mapped lines into gcovr's
source-line data. Existing non-excluded rows receive the greater compiler or
gcovr hit count; LLVM-mapped source lines missing from gcovr are added with
compiler-reported counts, including zero-hit lines and gcovr line-digest
metadata. Existing excluded rows are preserved, and branch and decision records
remain gcovr-authored. Every report is regenerated from the merged line data
and gcovr's original branch and decision data. This avoids interpreting Apple
Clang's gcov compatibility output with the GCC-oriented decision heuristic
while retaining the same coverage thresholds.

The merge removes a non-excluded gcovr line record only when LLVM supplies DA
records for its readable source file but none for that line, the source line
starts with `//` or an exact conditional-directive token (`#if`, `#ifdef`,
`#ifndef`, `#elif`, `#else`, `#endif`), and the record has neither branch nor
decision evidence. Filtering is disabled for an entire file containing a raw
string opener `R"`, block-comment opener `/*`, or a line ending in a backslash
after trimming whitespace. Source lines are split on newlines so form-feed and
vertical-tab whitespace do not alter compiler line numbers. Missing evidence,
macro definitions, executable lines, compiler-mapped zero-hit lines, and
excluded records are preserved. The hit overlay still applies to retained
records. The 98 percent changed-line and 90 percent changed-decision thresholds
and all branch and decision evidence remain unchanged.

CI regenerates these reports for the submitted revision and renders the gcovr
summary plus changed-code gate results on the GitHub Actions workflow summary
page. XML, JSON, Markdown, and HTML reports are generated evidence, not source
artifacts, and remain untracked. The detailed HTML files are also uploaded as
the `coverage-reports` workflow artifact.

The branch gate uses gcovr's `--decisions` records, so its denominator is
source-level C++ conditional and switch outcomes on changed lines. Raw GCC
control-flow edges are not used because they include compiler-generated
exception and cleanup paths that do not correspond to testable source branches.

## 8. Gate changes and failures

- Never disable or bypass an implemented merge gate to land a change.
- Changing a CI gate requires an approved living important-decisions entry,
  focused tooling tests, and review.
- A failing required test is fixed in production or in the test; it is not
  commented out or silently skipped.
- A temporary skip must reference an open issue and remain visible to reviewers;
  the current checker does not validate issue existence.
- There is no generic undocumented override for `all-tests`,
  `project-standards`, or `merge-gate`.

## 9. Test layout

C++ and Qt tests live under `Tests/` and are registered from
[`../../Tests/CMakeLists.txt`](../../Tests/CMakeLists.txt). Existing source and
test layout should be mirrored when adding a module. Test filenames use
`UnitTest_<Behavior>.cpp` or `UnitTest_<Behavior>.py` so the current registration
audit can find them.

DataFetcher currently has no registered pytest suite. When one is implemented,
its location, discovery command, dependencies, and merge status must be added
here rather than assumed.
