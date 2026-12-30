# Building the C++ workspace

This repository’s C++ code lives under `Src/` and is built with **CMake 3.24+**.
Core, Data, streaming Indicators, the Selectable Strategy path, Results,
result-backed Replay, and the limited Engine build in the default preset.
Bindings, Frontend, and App targets are implemented behind `BTE_BUILD_QT_APP`,
including the starter and Selectable Conditions Backtest page. The first
Python Script workflow is implemented in the optional managed-runtime app
profile. General Engine strategy execution, broker/accounting/metrics, and the
remaining canonical result families described in
[`Specs/StrategyAuthoring.md`](Specs/StrategyAuthoring.md) and
[`Specs/EngineReplayPnL.md`](Specs/EngineReplayPnL.md) remain planned.

## Prerequisites

- **CMake** 3.24 or newer
- **Make** or **Ninja** — presets use **Unix Makefiles** by default so Xcode Command Line Tools are enough; install Ninja (`brew install ninja`) if you prefer it.
- A **C++20** compiler (Apple Clang, upstream Clang, GCC 10+, or MSVC 2022)
- **Git** and the pinned **vcpkg** checkout below for SQLite 3.53.4. GoogleTest
  also uses Git on the first test configure.

Optional:

- **Qt 6.8+** (Core, Concurrent, Widgets, Charts, and Test when tests are enabled) when configuring with `BTE_BUILD_QT_APP=ON`
- **Local quality bootstrap:** Homebrew on macOS, or `apt` and `sudo` access on
  Ubuntu. `RunQuality.sh` installs the CI-compatible LLVM 18 analyzer toolchain,
  the remaining analyzers, and Python 3.12, then owns a hash-locked Python
  environment under `Output/QualityVenv/` automatically.
- **Bundled Python Script runtime:** macOS Apple Silicon, Python 3.12+ as a
  build-time profile assembler, and the six exact artifacts in
  `Output/PythonRuntimeArtifacts/`. The built `.app` includes CPython and all
  locked Python packages, so users do not install Python separately.

### Pinned SQLite setup

From the repository root, bootstrap the same immutable registry used by CI:

```bash
git clone --branch 2026.07.29 --depth 1 https://github.com/microsoft/vcpkg.git Output/Vcpkg
test "$(git -C Output/Vcpkg rev-parse HEAD)" = 9e593bb18ea69cc5095e012465dcd675a822ed0d
Output/Vcpkg/bootstrap-vcpkg.sh -disableMetrics
export VCPKG_ROOT="$PWD/Output/Vcpkg"
```

Run the clone/bootstrap once; export `VCPKG_ROOT` again in each new shell.
Before `project()`, CMake uses that environment variable to select the toolchain
unless the same vcpkg toolchain is supplied explicitly through
`CMAKE_TOOLCHAIN_FILE`. Configuration refuses to continue without a vcpkg
toolchain that installs the root [`vcpkg.json`](../vcpkg.json) in manifest
mode; exact host/system SQLite discovery is not an accepted fallback. The
immutable baseline selects SQLite 3.53.4 (port revision 0), and
`find_package(SQLite3 3.53.4 EXACT REQUIRED)` rejects a different library
version. Dependency provenance and the compatible public-domain license are
recorded in
[`Decisions/Dependencies.md`](Decisions/Dependencies.md).

Use a fresh build directory when switching an existing system-SQLite build to
vcpkg; cached library paths and toolchain settings can outlive reconfiguration.
For example, configure with `cmake --preset dev -B Output/ManifestDev`, then
build with `cmake --build Output/ManifestDev` and test with
`ctest --test-dir Output/ManifestDev --output-on-failure`. The root scripts and
other commands below inherit `VCPKG_ROOT`; no Homebrew SQLite probe is used.

### Windows x64 development build

The Windows preset is configured for Visual Studio 2022 with the Desktop
development with C++ workload, the Windows SDK, and the `x64-windows` vcpkg
triplet. Install CMake 3.24+, Git, Python 3.12, and Qt 6.9 for MSVC 2022 x64
including Qt Charts. Open PowerShell in the repository root. Set
`CMAKE_PREFIX_PATH` to the Qt installation prefix and add its `bin` directory
to `PATH` before configuring so Qt libraries and plugins can be discovered.

```powershell
git clone --branch 2026.07.29 --depth 1 https://github.com/microsoft/vcpkg.git Output/Vcpkg
if ((git -C Output/Vcpkg rev-parse HEAD) -ne '9e593bb18ea69cc5095e012465dcd675a822ed0d') { throw 'Unexpected vcpkg revision' }
& .\Output\Vcpkg\bootstrap-vcpkg.bat -disableMetrics
if ($LASTEXITCODE -ne 0) { throw 'vcpkg bootstrap failed' }
$env:VCPKG_ROOT = (Resolve-Path Output/Vcpkg).Path
python -m venv Output/DataFetcherTestVenv
$testPython = (Resolve-Path Output/DataFetcherTestVenv/Scripts/python.exe).Path
& $testPython -m pip install --requirement DataFetcher/requirements.txt
cmake --preset qt-dev-windows -DCMAKE_COMPILE_WARNING_AS_ERROR=ON "-DPython3_EXECUTABLE=$testPython"
cmake --build --preset qt-dev-windows --parallel
$env:BTE_REQUIRE_DATAFETCHER_TEST_DEPENDENCIES = '1'
ctest --preset qt-dev-windows --show-only=json-v1 | Set-Content -Encoding utf8 Output/qt-dev-windows/CTestInventory.json
ctest --preset qt-dev-windows --no-tests=error --output-on-failure --test-output-size-passed 1048576 --output-junit "$(Get-Location)/Output/qt-dev-windows/CTestResults.xml"
& $testPython Tools/CheckPlatformTestReport.py --inventory Output/qt-dev-windows/CTestInventory.json --report Output/qt-dev-windows/CTestResults.xml --qt-log-directory Output/qt-dev-windows/Tests --platform Windows
```

The preset uses Debug for local build and test. Windows CI uses Release with
`cmake --build --preset qt-dev-windows --config Release` and
`ctest --preset qt-dev-windows -C Release` to exercise optimized Qt rendering.
Hosted Windows Server x64 and Windows 11 ARM64 x64-emulation validation are
merge-blocking. Native Windows 11 x64 release acceptance remains separate.

To verify an exchanged synthetic Result artifact, use the replay-only test
executable from the same build and an extracted fixture directory:

```powershell
& $testPython Tools/VerifyCanonicalExchange.py --consumer Output/qt-dev-windows/Tests/Debug/bte_canonical_exchange_tests.exe --import-directory Output/CanonicalImports/Fixture
```

The Windows hosted CI jobs use Windows Server 2025 x64 and Windows 11 ARM64.
The latter executes x64 binaries under emulation. Native Windows 11 x64
release acceptance requires a separate run on that architecture and OS.
Headless automated Qt tests run with the offscreen plugin.
The hosted runner includes Visual Studio 2026, so its configure command adds
`-G 'Visual Studio 18 2026'` to the same preset (requires CMake 4.2 or newer).
The MSVC 2022 Qt binary package is compatible with the newer MSVC linker.

## Root developer scripts

From the repo root, rebuild and run every registered backend and Qt test:

```bash
./RunTest.sh              # default: ctest output on failure (preset)
./RunTest.sh --verbose    # or -v — full ctest verbose output
```

Rebuild the warning-clean Qt application and launch its frontend window:

```bash
./Launch.sh
```

`Launch.sh` also prepares the limited immutable developer snapshot used by the
implemented Backtest path. With no data environment configured and no local
DuckDB, it runs the separate `bte_snapshot_builder` process over 19 tracked hourly symbols. Set
`BTE_DEV_SYMBOLS` to a space-separated list of tracked hourly symbols to
choose a different set. The builder publishes content-addressed artifacts under
`Output/DevData`, then
passes the resulting store and exact snapshot ID to the application. This is a
local developer workflow, not release-data packaging; the empty calendar and
split-manifest digests explicitly mean those release inputs are unavailable.
On native macOS Apple Silicon, `Launch.sh` also enables the managed Python
Script runtime and bundles it into the app. It expects the verified locked
artifacts under `Output/PythonRuntimeArtifacts`; prepare them with the download
command in [Bundled Python Script runtime](#bundled-python-script-runtime-macos-apple-silicon),
or point `BTE_PYTHON_RUNTIME_ARTIFACTS_DIR` at an existing verified cache. If
the cache is missing or invalid, CMake stops before the app launches. Other
platforms keep the unbundled developer app because the locked runtime profile is
currently supported only on Apple Silicon.

### Local automatic market-data updates

For the local user-owned DuckDB update process, prepare a separate Python 3.12
environment once (it is not the managed Strategy runtime):

```sh
python3.12 -m venv Output/MarketDataVenv
Output/MarketDataVenv/bin/python -m pip install -r DataFetcher/requirements.txt
```

When `StockData/MarketData.duckdb` exists, `Launch.sh` configures the updater
with this environment, the database, the snapshot builder, and `Output/DevData`.
It starts the UI without building a CSV snapshot and reuses a published mixed
snapshot pointer when available. The app publishes a baseline from the DuckDB,
then updates in the background and schedules another attempt hourly. If the
runtime or database is unavailable, the status bar reports that failure.
The launcher stores the local updater paths in user settings so a subsequent
direct app launch can restore them; no credentials are stored. An explicitly
configured `BTE_MARKET_UPDATE_PYTHON`, `BTE_MARKET_UPDATE_ROOT`,
`BTE_MARKET_UPDATE_DB`, or `BTE_MARKET_UPDATE_BUILDER` overrides its default.

The updater is a local research workflow. It never overwrites existing provider
rows, and it marks missing or unverified minutes and historical coverage. Yahoo
adjustment basis, source completeness, and redistribution rights are not
verified. The Market Monitor's WebSocket quote preview remains manual.

Seven-column CSVs do not carry a timeframe in each row. `GetFromDb.py` therefore
writes a hash-bound `SourceManifest.btesource` declaration for each exported
file, and the snapshot builder rejects a missing declaration, unsupported
timeframe, or exact-byte SHA-256 mismatch. The explicit `schemaName` CSV form
remains supported, including when metadata columns follow the canonical OHLCV
columns. The V1 sidecar records timeframe and hash only. When a CSV includes
`source`, `session`, and `adjustmentBasis`, the builder checks them against the
selected profile. `vendorExtendedHours` remains the default. It accepts rows
with provider `databento`, session `all`, and adjustment basis `raw`, plus legacy
extracts without complete provider metadata. Explicit `yahooRegularSession`
local research accepts complete Yahoo identity with basis `unknown`, as written
by `FetchYahoo.py`; it rejects `raw` and `splitAdjusted`. The builder does not
verify Yahoo price adjustment or complete split coverage. Best-effort exported
event observations are retained in the snapshot and Result warning. Do not relabel
exports as raw. The hashed snapshot manifest and recorded Result warnings state
research only, unknown/unverified split coverage, best-effort or unavailable events, no automatic
split adjustment, later-split effects, and unverified calendar completeness. The manifest and every selection
retain the profile name. The builder never relabels Yahoo rows as extended-hours
data. See
[Data Layer §2](Specs/DataLayer.md#2-source-roles) for the provenance and
identity contract. A successful local snapshot build validates the declared
source identity and exact file hashes. It does not verify Yahoo price adjustment
or corporate-action completeness, and it does not make the developer snapshot
suitable for redistribution.

To prepare an isolated local Yahoo research snapshot after exporting complete
provenance to `Output/YahooExport` (see [[../DataFetcher/README|DataFetcher]]):

```bash
# Empty-content hashes identify unavailable manifests, not verified no-split data.
unavailable=$(python3 -c 'import hashlib; print(hashlib.sha256(b"").hexdigest())')
Output/dev/Src/Backend/Data/bte_snapshot_builder \
  --profile yahooRegularSession Output/YahooExport Output/YahooResearchData \
  "$unavailable" "$unavailable" NVDA
```

The command prints only the snapshot ID to stdout and the research warning to
stderr. Supply that ID and `Output/YahooResearchData` through the existing
`BTE_DATA_SNAPSHOT_ID`/`BTE_DATA_STORE` pair below. This does not install Qt,
validate the desktop UI, fetch split events, or satisfy public release gates.

To use an already prepared snapshot, set both `BTE_DATA_STORE` and
`BTE_DATA_SNAPSHOT_ID`. The launcher preserves that pair after validating the
64-character lowercase hexadecimal ID and manifest path. Supplying only one,
an invalid ID, or a missing manifest fails before the application starts.

Immediately before starting the freshly built binary, `Launch.sh` prints its
checkout path, Git branch and commit, dirty state, application SHA-256 digest,
and selected snapshot ID. The same values are available in the launched app
under **Help → Build Information**. Launching the binary directly without the
launcher reports unavailable provenance fields rather than claiming a release.
A directory without a Git commit is reported as
`unavailable`/`unknown`, not presented as a clean release. The launcher never
fetches or switches branches: invoke it from the checkout you intend to run.
The printed digest identifies the executable bytes; it does not certify the
market-data snapshot or convert the developer snapshot into release data.

Both scripts use the `qt-dev` configuration, so Qt 6.8+ is required.
`Launch.sh` builds into `Output/qt-dev`; `RunTest.sh` builds into the separate
`Output/qt-test` directory so its runtime choice cannot remove the launcher app's
runtime. `RunTest.sh` explicitly disables the managed runtime by default,
matching the implemented all-tests workflow. On macOS Apple Silicon,
`./RunTest.sh --managed-runtime` explicitly enables the bundled profile and its
tests. The script reports the selected profile and fails if no tests are registered. Other
`*.sh` files remain ignored unless explicitly added to `.gitignore`.

### Bundled Python Script runtime (macOS Apple Silicon)

The default developer build does not enable Python Script. To build an app
that carries its own locked CPython runtime, prepare the exact upstream files
once, then configure, build, and run the bundle and worker integration tests:

```bash
python3 Tools/BuildPythonRuntime.py \
  --download-artifacts \
  --artifacts-dir Output/PythonRuntimeArtifacts
cmake --preset qt-dev -DBTE_BUNDLE_MANAGED_PYTHON_RUNTIME=ON
cmake --build --preset qt-dev
ctest --preset qt-dev --output-on-failure
```

The download command verifies every SHA-256 from
[`Specs/BuildDistribution.md`](Specs/BuildDistribution.md) before it stores an
artifact. Configuration and profile assembly then work offline and fail on a
missing or changed artifact. The app embeds the runtime under
`Contents/Resources/RuntimeProfiles/`; CTest verifies the complete bundle and
starts a strategy worker using the assembled profile. This build option is
limited to macOS Apple Silicon and does not by itself create a signed or
redistributable installer.

## Quick start (macOS / Linux)

```bash
# From the repository root
cmake --preset dev
cmake --build --preset dev
ctest --preset dev
```

This configures `Output/dev`, builds the default backend targets and registered
non-Qt tests, then runs them.

### Sanitizers (Clang / GCC)

Use the `dev-sanitize` preset to turn on AddressSanitizer and UndefinedBehaviorSanitizer:

```bash
cmake --preset dev-sanitize
cmake --build --preset dev-sanitize
ctest --preset dev-sanitize
```

ThreadSanitizer is a separate preset because its runtime cannot be combined
with ASan/UBSan:

```bash
cmake --preset dev-tsan
cmake --build --preset dev-tsan
ctest --preset dev-tsan
```

These presets support Clang/GNU. A checked-in MSVC sanitizer workflow is not
available.

## Manual configure (no preset)

After exporting `VCPKG_ROOT` as shown above:

```bash
cmake -S . -B Output -G "Unix Makefiles" -DCMAKE_BUILD_TYPE=Debug -DBTE_BUILD_TESTS=ON
cmake --build Output
cd Output && ctest --output-on-failure
```

## CMake options

| Option             | Default | Meaning                                      |
| ------------------ | ------- | -------------------------------------------- |
| `BTE_BUILD_TESTS`  | `ON`    | Fetch Google Test and build `Tests/` targets |
| `BTE_SANITIZERS`   | `OFF`   | ASan/UBSan on Clang/GNU when set to `ON`     |
| `BTE_THREAD_SANITIZER` | `OFF` | TSan on Clang/GNU; mutually exclusive with `BTE_SANITIZERS` |
| `BTE_BUILD_QT_APP` | `OFF`   | Build the optional Qt desktop app shell and frontend smoke tests |
| `BTE_BUNDLE_MANAGED_PYTHON_RUNTIME` | `OFF` | Build the locked macOS Apple Silicon Python profile into the app bundle; requires `BTE_BUILD_QT_APP=ON` |
| `BTE_PYTHON_RUNTIME_ARTIFACTS_DIR` | `Output/PythonRuntimeArtifacts` | Offline cache of the exact CPython archive and package wheels |
| `BTE_COVERAGE`     | `OFF`   | Add gcov-compatible test coverage instrumentation |

### Developer-only Market Monitor configuration

The **Market Monitor** tab (`MarketMonitorTab`) is manual-start only and
accepts two optional environment variables (it never falls back to system
Python or the bundled strategy runtime):

- `BTE_MARKET_MONITOR_PYTHON`: absolute path to an external Python 3.12+
  interpreter with `DataFetcher/requirements.txt` (and `websockets` for
  loopback tests) installed, e.g. `Output/DataFetcherTestVenv/bin/python`.
- `BTE_MARKET_MONITOR_SCRIPT`: path to `DataFetcher/YahooDualTrackMonitor.py`
  (defaults to `<cwd>/DataFetcher/YahooDualTrackMonitor.py` when present).
  Developer Settings default to collapsed when both paths resolve to valid
  files; HTTP bars default to `1h` (`--bar-interval 1h`), with `1m` optional.

The `analysis` and `coverage` presets back the merge-blocking quality jobs.
Analyzer and changed-code coverage commands are documented in
[`Specs/CiDevFlow.md`](Specs/CiDevFlow.md) §7.

Before pushing C++ work or requesting CI, run the complete local equivalents on
the committed revision:

```bash
./RunTest.sh
./RunQuality.sh --base origin/main --head HEAD
```

`RunQuality.sh` runs full-project clang-tidy, cppcheck, IWYU, and scan-build,
all coverage-instrumented registered tests, the 98%
changed-line gate, and the 90% changed-branch gate. During iteration,
`./RunQuality.sh --fast` skips scan-build; it does not replace the complete
pre-CI run. Its first invocation installs missing quality tools and creates its
private hash-locked coverage environment (`Output/QualityVenv/`) plus an
isolated DataFetcher test environment (`Output/DataFetcherTestVenv/`); no
activation or `PATH` setup is required.
Reports are written to `Output/CoverageReport/` and remain untracked.

After a GitHub Actions run, the coverage totals and changed-code gate results
are rendered on the workflow summary page. For annotated source details, open
the run's **Artifacts** section, download `coverage-reports`, extract it, and
open `coverage.html`. The local report is
`Output/CoverageReport/index.html`.

## Optional Qt app shell

The repository builds non-Qt backend targets by default. To build the
implemented Qt app shell and all currently registered tests, install Qt 6.8+
and configure with:

```bash
cmake --preset qt-dev
cmake --build --preset qt-dev
ctest --preset qt-dev
```

If CMake cannot find Qt, set `CMAKE_PREFIX_PATH` to your Qt install prefix before
configuring.

## Layout

| Path                         | Role                                              |
| ---------------------------- | ------------------------------------------------- |
| `CMakeLists.txt`             | Root project, optional tests, FetchContent (GTest) |
| `CMakePresets.json`        | `dev`, `qt-dev`, `qt-dev-windows`, `dev-sanitize`, `dev-tsan`, `analysis`, `coverage`, `release` |
| `Output/<preset>/`        | CMake binary directory (gitignored; e.g. `Output/dev`) |
| `CMake/CompilerWarnings.cmake` | Shared warning flags                            |
| `CMake/Sanitizers.cmake`   | ASan/UBSan or TSan instrumentation                 |
| `Src/Backend/Core/Include/Bte/Core/` | Public headers (e.g. `Bar.h`)                       |
| `Src/Backend/Core/Private/`           | Implementation `.cpp` files for Core              |
| `Tests/`                   | Google Test sources (`UnitTest_<Thing>.cpp`; see `Docs/Specs/BackendCore.md` §2) |

## Turning tests off

Release-style builds disable tests in the `release` preset (`BTE_BUILD_TESTS=OFF`). You can also pass `-DBTE_BUILD_TESTS=OFF` when invoking CMake manually.
