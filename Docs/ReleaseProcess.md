# Release Process

> **Status:** Target process. The locked managed Python runtime builder,
> artifact-lock verification, and macOS Apple Silicon `.app` integration are
> implemented locally and exercised by the runtime and bundle test workflows.
> Signed full installers, clean-machine release acceptance, and manual
> publication are not implemented yet.

## Implemented local runtime assembly

The macOS Apple Silicon developer workflow can download or verify the exact
locked runtime artifacts, assemble the managed profile, and include it in the
application bundle. `Tools/BuildPythonRuntime.py` owns artifact verification,
profile assembly, the integrity manifest, and the SPDX SBOM. `Launch.sh` and
`Src/App/CMakeLists.txt` connect that profile to the `.app` bundle. The exact
commands are in [`BUILD.md`](BUILD.md#bundled-python-script-runtime-macos-apple-silicon).

The builder is covered by
[`UnitTest_PythonRuntimeBuilder.py`](../Tests/Unit/Tools/UnitTest_PythonRuntimeBuilder.py).
With the managed profile enabled, CTest verifies the assembled app bundle and
runs the managed worker workflow; the macOS coverage job downloads and
verifies the locked artifacts before enabling that profile. These checks
verify the local runtime integration, not a signed installer or clean-machine
release installation.

## Versioning

- Application releases use semantic versioning.
- Strategy API, result schema, and data manifest are versioned independently.
- A breaking stored-artifact change requires a migration or an explicit compatibility rejection.

## Release readiness

- Canonical specs and changelog match implemented behavior.
- All currently configured required checks pass on `main`.
- The public-behavior test inventory has positive, negative, and meaningful boundary coverage for changed behavior.
- Every bug fix or behavior change has a regression test.
- Dependency licenses and notices are complete.
- Product-release evidence records redistribution rights for every included
  dataset, the source and terms for a verified, redistribution-cleared split
  manifest, and the exact snapshot hashes.
- The data snapshot has a validated, content-addressed manifest.
- The local macOS Apple Silicon bundle workflow assembles the locked Python
  runtime and runs bundle and worker verification. Signed-installer,
  clean-machine install/upgrade/uninstall, and publication checks remain release
  gates.
- Install, launch, sample backtest, saved result, replay, and uninstall pass on each supported platform.

## Cut and publish

1. Open a release PR that bumps the version and finalizes the changelog.
2. Merge only after all implemented required checks pass.
3. Create a signed version tag from the merge commit.
4. Build platform artifacts from that tag in a clean environment.
5. Sign/notarize artifacts and the data manifest.
6. Test artifacts on clean supported systems.
7. Publish checksums, notices, compatibility versions, and known limitations with the release.

There is no emergency bypass. A bad release is withdrawn or followed by a tested patch release; user results and data snapshots remain recoverable.

## Not implemented yet

- Native Windows 11 x64 desktop baseline verification and complete
  supported-platform release acceptance. Hosted Windows Server development CI
  and canonical Result exchange are part of the pre-merge workflow described
  in [CI and Development Flow](Specs/CiDevFlow.md).
- Installer generation and clean-machine smoke automation.
- Code signing, notarization, and signed manifest flow.
- Release acceptance of the managed runtime on clean supported machines and
  runtime profiles for other supported platforms.
- Managed-data licensing and release validation gates.
- Manual artifact publication and withdrawal procedure.

V1 has no updater, launcher, delta patcher, or automated publication contract.

See [`Specs/BuildDistribution.md`](Specs/BuildDistribution.md) for the release
contract and [`Specs/CiDevFlow.md`](Specs/CiDevFlow.md) for current gate truth.
