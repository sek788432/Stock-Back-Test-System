#!/usr/bin/env bash
# Run the merge-blocking static-analysis and changed-coverage checks locally.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "$ROOT"

base="origin/main"
head="HEAD"
run_scan_build=1
run_project_standards=1
run_static_analysis=1
operating_system="${BTE_QUALITY_OS:-$(uname -s)}"

usage() {
  echo "Usage: $0 [--base <revision>] [--head <revision>] [--fast | --coverage-only]"
  echo "  Runs full-project clang-tidy, cppcheck, IWYU, scan-build, and changed-code coverage."
  echo "  --fast skips the slower whole-tree scan-build pass."
  echo "  --coverage-only runs changed-code coverage using Clang source-based profiles."
}

while [[ $# -gt 0 ]]; do
  case "$1" in
    --base)
      [[ $# -ge 2 ]] || { echo "--base requires a revision" >&2; exit 2; }
      base="$2"
      shift 2
      ;;
    --head)
      [[ $# -ge 2 ]] || { echo "--head requires a revision" >&2; exit 2; }
      head="$2"
      shift 2
      ;;
    --fast)
      run_scan_build=0
      shift
      ;;
    --coverage-only)
      run_project_standards=0
      run_static_analysis=0
      run_scan_build=0
      shift
      ;;
    -h | --help)
      usage
      exit 0
      ;;
    *)
      echo "Unknown option: $1" >&2
      usage >&2
      exit 2
      ;;
  esac
done

resolve_revision() {
  git rev-parse --verify "$1^{commit}" 2>/dev/null || {
    echo "Revision does not resolve to a commit: $1" >&2
    exit 2
  }
}

base_commit="$(resolve_revision "$base")"
head_commit="$(resolve_revision "$head")"
checked_out_commit="$(git rev-parse --verify HEAD)"
if [[ "$head_commit" != "$checked_out_commit" ]]; then
  echo "--head must resolve to the checked-out HEAD ($checked_out_commit)." >&2
  exit 2
fi
if [[ -n "$(git status --porcelain --untracked-files=all)" ]]; then
  echo "RunQuality.sh requires a clean working tree so results describe the committed HEAD." >&2
  exit 2
fi
base="$base_commit"
head="$head_commit"
coverage_base="$(git merge-base "$base" "$head")" || {
  echo "Unable to resolve the changed-code merge base." >&2
  exit 2
}
if [[ -z "$coverage_base" ]]; then
  echo "Unable to resolve the changed-code merge base." >&2
  exit 2
fi
echo "Changed-code coverage range: ${coverage_base}...${head}"

find_command() {
  local candidate
  for candidate in "$@"; do
    if command -v "$candidate" >/dev/null 2>&1; then
      command -v "$candidate"
      return 0
    fi
  done
  echo "Required command not found: $*" >&2
  return 2
}

has_command() {
  local candidate
  for candidate in "$@"; do
    if command -v "$candidate" >/dev/null 2>&1; then
      return 0
    fi
  done
  return 1
}

has_llvm_18_toolchain() {
  case "$operating_system" in
    Darwin)
      has_command clang clang++ clang-format clang-tidy && \
        clang --version 2>/dev/null | grep -Eq 'version 18([. ]|$)'
      ;;
    Linux)
      has_command clang-18 clang++-18 clang-format-18 clang-tidy-18
      ;;
    *)
      return 1
      ;;
  esac
}

prepend_homebrew_paths() {
  if ! command -v brew >/dev/null 2>&1; then
    return
  fi
  local formula_prefix
  formula_prefix="$(brew --prefix llvm@18 2>/dev/null || true)"
  if [[ -n "$formula_prefix" ]]; then
    PATH="$formula_prefix/bin:$PATH"
  fi
  formula_prefix="$(brew --prefix python@3.12 2>/dev/null || true)"
  if [[ -n "$formula_prefix" ]]; then
    PATH="$formula_prefix/bin:$PATH"
  fi
  export PATH
}

bootstrap_system_tools() {
  local packages=()
  if ! has_llvm_18_toolchain || \
     { [[ "$run_scan_build" -eq 1 ]] && ! has_command scan-build-18 scan-build; }; then
    if [[ "$operating_system" == "Darwin" ]]; then
      packages+=(llvm@18)
    else
      packages+=(llvm)
    fi
  fi
  if ! has_command cppcheck; then
    packages+=(cppcheck)
  fi
  if ! has_command iwyu_tool.py iwyu_tool; then
    packages+=(include-what-you-use)
  fi

  if [[ "${#packages[@]}" -eq 0 ]]; then
    return
  fi

  case "$operating_system" in
    Darwin)
      if ! command -v brew >/dev/null 2>&1; then
        echo "Homebrew is required to bootstrap local quality tools on macOS." >&2
        exit 2
      fi
      echo "== First-run setup: installing ${packages[*]} with Homebrew =="
      brew install "${packages[@]}"
      prepend_homebrew_paths
      ;;
    Linux)
      if ! command -v apt-get >/dev/null 2>&1; then
        echo "Automatic quality-tool setup currently supports apt-based Linux distributions." >&2
        exit 2
      fi
      local apt_prefix=()
      if [[ "$(id -u)" -ne 0 ]]; then
        apt_prefix+=(sudo)
      fi
      echo "== First-run setup: installing quality tools with apt =="
      "${apt_prefix[@]}" apt-get update
      "${apt_prefix[@]}" apt-get install --yes \
        clang-18 clang-format-18 clang-tidy-18 clang-tools-18 cppcheck iwyu \
        python3.12 python3.12-venv
      ;;
    *)
      echo "Automatic quality-tool setup is not supported on $operating_system." >&2
      exit 2
      ;;
  esac
}

find_python_312() {
  local candidate resolved
  for candidate in python3.12 python3; do
    resolved="$(command -v "$candidate" 2>/dev/null || true)"
    if [[ -n "$resolved" ]] && "$resolved" -c \
      'import sys; raise SystemExit(sys.version_info[:2] != (3, 12))'; then
      echo "$resolved"
      return 0
    fi
  done
  return 1
}

bootstrap_python_tools() {
  if [[ -n "${BTE_QUALITY_PYTHON:-}" && -n "${BTE_QUALITY_DIFF_COVER:-}" ]]; then
    quality_python="$BTE_QUALITY_PYTHON"
    diff_cover="$BTE_QUALITY_DIFF_COVER"
    datafetcher_test_python="${BTE_DATAFETCHER_TEST_PYTHON:-$quality_python}"
    return
  fi

  local python_312
  python_312="$(find_python_312 || true)"
  if [[ -z "$python_312" ]]; then
    case "$operating_system" in
      Darwin)
        if ! command -v brew >/dev/null 2>&1; then
          echo "Homebrew is required to bootstrap Python 3.12 on macOS." >&2
          exit 2
        fi
        echo "== First-run setup: installing Python 3.12 with Homebrew =="
        brew install python@3.12
        prepend_homebrew_paths
        python_312="$(find_python_312 || true)"
        ;;
      Linux)
        local apt_prefix=()
        if [[ "$(id -u)" -ne 0 ]]; then
          apt_prefix+=(sudo)
        fi
        echo "== First-run setup: installing Python 3.12 with apt =="
        "${apt_prefix[@]}" apt-get update
        "${apt_prefix[@]}" apt-get install --yes python3.12 python3.12-venv
        python_312="$(find_python_312 || true)"
        ;;
    esac
  fi
  if [[ -z "$python_312" ]]; then
    echo "Python 3.12 could not be bootstrapped." >&2
    exit 2
  fi

  local quality_environment="Output/QualityVenv"
  local requirements="Tools/CoverageRequirements.txt"
  local requirements_stamp="$quality_environment/CoverageRequirements.txt"
  if [[ ! -x "$quality_environment/bin/python" ]] || \
     [[ ! -x "$quality_environment/bin/diff-cover" ]] || \
     ! cmp -s "$requirements" "$requirements_stamp"; then
    echo "== First-run setup: creating the locked coverage environment =="
    "$python_312" -m venv "$quality_environment"
    "$quality_environment/bin/python" -m pip install \
      --disable-pip-version-check \
      --only-binary=:all: \
      --require-hashes \
      --requirement "$requirements"
    cp "$requirements" "$requirements_stamp"
  fi
  quality_python="$ROOT/$quality_environment/bin/python"
  diff_cover="$quality_environment/bin/diff-cover"

  if [[ -n "${BTE_DATAFETCHER_TEST_PYTHON:-}" ]]; then
    datafetcher_test_python="$BTE_DATAFETCHER_TEST_PYTHON"
    return
  fi
  local datafetcher_environment="Output/DataFetcherTestVenv"
  local datafetcher_requirements="DataFetcher/requirements.txt"
  local datafetcher_stamp="$datafetcher_environment/DataFetcherRequirements.txt"
  if [[ ! -x "$datafetcher_environment/bin/python" ]] || \
     ! cmp -s "$datafetcher_requirements" "$datafetcher_stamp"; then
    echo "== First-run setup: creating the isolated DataFetcher test environment =="
    "$python_312" -m venv "$datafetcher_environment"
    "$datafetcher_environment/bin/python" -m pip install \
      --disable-pip-version-check \
      --requirement "$datafetcher_requirements"
    cp "$datafetcher_requirements" "$datafetcher_stamp"
  fi
  datafetcher_test_python="$ROOT/$datafetcher_environment/bin/python"
}

if [[ -z "${BTE_QUALITY_PYTHON:-}" || -z "${BTE_QUALITY_DIFF_COVER:-}" ]]; then
  prepend_homebrew_paths
fi
if [[ "$run_static_analysis" -eq 1 || "$run_scan_build" -eq 1 ]]; then
  bootstrap_system_tools
fi
bootstrap_python_tools

find_command cmake >/dev/null
find_command ctest >/dev/null
if [[ "$run_static_analysis" -eq 1 ]]; then
  find_command clang-tidy-18 clang-tidy >/dev/null
  find_command clang-format-18 clang-format >/dev/null
  find_command cppcheck >/dev/null
  find_command iwyu_tool.py iwyu_tool >/dev/null
  clang_compiler="$(find_command clang-18 clang)"
  clangxx_compiler="$(find_command clang++-18 clang++)"
fi

scan_build=""
if [[ "$run_scan_build" -eq 1 ]]; then
  scan_build="$(find_command scan-build-18 scan-build)"
fi

"$quality_python" -c 'import gcovr' >/dev/null 2>&1 || {
  echo "The bootstrapped quality environment does not contain gcovr." >&2
  exit 2
}

if [[ "$run_project_standards" -eq 1 ]]; then
  echo "== Project standards and clang-format: ${head} =="
  "$quality_python" Tools/CheckProjectStandards.py \
    --full-tree --clang-format --base "$base" --head "$head"
fi

if [[ "$run_static_analysis" -eq 1 ]]; then
  echo "== Full-project static analysis: ${head} =="
  analysis_arguments=(-DBTE_BUILD_QT_APP=ON)
  if [[ "$operating_system" == "Darwin" ]]; then
    analysis_arguments+=("-DCMAKE_OSX_SYSROOT=$(xcrun --show-sdk-path)")
  fi
  cmake -E remove_directory Output/analysis
  CC="$clang_compiler" CXX="$clangxx_compiler" \
    cmake --preset analysis "${analysis_arguments[@]}"
  cmake --build --preset analysis --parallel
  "$quality_python" Tools/RunStaticAnalysis.py clang-tidy
  "$quality_python" Tools/RunStaticAnalysis.py cppcheck
  "$quality_python" Tools/RunStaticAnalysis.py iwyu
fi

if [[ "$run_scan_build" -eq 1 ]]; then
  cmake -E remove_directory Output/scan-build
  cmake -E remove_directory Output/scan-build-reports
  # Configure outside scan-build so dependency-manager builds are not reported
  # as project defects. The analyzer wraps only this repository's build graph.
  CC="$clang_compiler" CXX="$clangxx_compiler" \
    cmake -S . -B Output/scan-build -DBTE_BUILD_TESTS=OFF -DBTE_BUILD_QT_APP=ON
  "$scan_build" --use-analyzer="$clang_compiler" \
    --status-bugs --keep-empty -o Output/scan-build-reports \
    cmake --build Output/scan-build --parallel
fi

echo "== Changed-code coverage: ${base}..${head} =="
if [[ -z "${CC:-}" ]]; then
  CC="${clang_compiler:-$(find_command clang-18 clang)}"
fi
if [[ -z "${CXX:-}" ]]; then
  CXX="${clangxx_compiler:-$(find_command clang++-18 clang++)}"
fi
export CC CXX
cmake -E remove_directory Output/coverage
coverage_arguments=(-DBTE_BUILD_QT_APP=ON)
include_managed_python_runtime=0
coverage_arguments+=("-DPython3_EXECUTABLE=$(command -v "$datafetcher_test_python")")
export BTE_REQUIRE_DATAFETCHER_TEST_DEPENDENCIES=1
if [[ "$operating_system" == "Darwin" && "$(uname -m)" == "arm64" ]]; then
  runtime_artifacts_dir="${BTE_PYTHON_RUNTIME_ARTIFACTS_DIR:-${ROOT}/Output/PythonRuntimeArtifacts}"
  if "$quality_python" Tools/BuildPythonRuntime.py \
    --verify-artifacts --artifacts-dir "$runtime_artifacts_dir"; then
    echo "Including verified managed Python runtime in coverage."
    include_managed_python_runtime=1
    coverage_arguments+=(
      -DBTE_BUNDLE_MANAGED_PYTHON_RUNTIME=ON
      "-DBTE_PYTHON_RUNTIME_ARTIFACTS_DIR=$runtime_artifacts_dir"
    )
  else
    echo "Skipping managed Python runtime coverage: locked runtime artifacts are unavailable."
  fi
fi
CC="$CC" CXX="$CXX" \
  cmake --preset coverage "${coverage_arguments[@]}"
if [[ "$include_managed_python_runtime" -eq 1 ]]; then
  # Import verification is CPU- and I/O-intensive; finish it before parallel C++ compilation.
  cmake --build --preset coverage --target bte_python_runtime_profile
fi
cmake --build --preset coverage --parallel

coverage_format="$(sed -n 's/^BTE_COVERAGE_FORMAT:INTERNAL=//p' Output/coverage/CMakeCache.txt)"
gcov_arguments=()
case "$coverage_format" in
  llvm-source-based)
    profile_directory="$ROOT/Output/coverage/profiles"
    coverage_binaries_file="Output/coverage/coverage-binaries.txt"
    cmake -E make_directory "$profile_directory"
    LLVM_PROFILE_FILE="$profile_directory/%p-%m.profraw" \
      ctest --preset coverage --no-tests=error
    "$quality_python" Tools/ListCoverageBinaries.py \
      --build-dir Output/coverage \
      --output "$coverage_binaries_file"

    if has_command llvm-profdata-18 llvm-profdata; then
      llvm_profdata="$(find_command llvm-profdata-18 llvm-profdata)"
    elif [[ "$operating_system" == "Darwin" ]]; then
      llvm_profdata="$(xcrun --find llvm-profdata)"
    else
      echo "llvm-profdata is required for Clang source-based coverage." >&2
      exit 2
    fi

    llvm_coverage_binaries=()
    while IFS= read -r coverage_binary; do
      [[ -n "$coverage_binary" ]] || continue
      if [[ "${#llvm_coverage_binaries[@]}" -eq 0 ]]; then
        llvm_coverage_binaries+=(--llvm-cov-binary "$coverage_binary")
      else
        # gcovr forwards these verbatim to llvm-cov export; bare positional
        # paths after the first binary are source filters, not extra objects.
        llvm_coverage_binaries+=("--llvm-cov-binary=--object=$coverage_binary")
      fi
    done < "$coverage_binaries_file"
    if [[ "${#llvm_coverage_binaries[@]}" -eq 0 ]]; then
      echo "No instrumented test binaries were collected for LLVM coverage." >&2
      exit 2
    fi

    llvm_cov="$(dirname "$llvm_profdata")/$(basename "$llvm_profdata" | sed 's/llvm-profdata/llvm-cov/')"
    if [[ ! -x "$llvm_cov" ]]; then
      echo "The matching llvm-cov executable is unavailable beside $llvm_profdata." >&2
      exit 2
    fi

    llvm_cov_objects=()
    first_coverage_binary=""
    while IFS= read -r coverage_binary; do
      [[ -n "$coverage_binary" ]] || continue
      if [[ -z "$first_coverage_binary" ]]; then
        first_coverage_binary="$coverage_binary"
      else
        llvm_cov_objects+=(--object "$coverage_binary")
      fi
    done < "$coverage_binaries_file"
    merged_profile="Output/coverage/coverage.profdata"
    "$llvm_profdata" merge -sparse "$profile_directory"/*.profraw \
      -o "$merged_profile"
    llvm_lcov="Output/coverage/coverage.lcov"
    if [[ "${#llvm_cov_objects[@]}" -gt 0 ]]; then
      "$llvm_cov" export --format=lcov \
        --instr-profile="$merged_profile" \
        "$first_coverage_binary" "${llvm_cov_objects[@]}" > "$llvm_lcov"
    else
      "$llvm_cov" export --format=lcov \
        --instr-profile="$merged_profile" \
        "$first_coverage_binary" > "$llvm_lcov"
    fi
    # gcovr exports LLVM data once per search-path profile. Point it at the
    # indexed aggregate through a .profraw alias instead of re-exporting every
    # process profile across every instrumented binary.
    merged_profile_search_path="Output/coverage/coverage-merged.profraw"
    rm -f "$merged_profile_search_path"
    cmake -E create_symlink "$(basename "$merged_profile")" \
      "$merged_profile_search_path"
    gcov_arguments+=(--llvm-profdata-executable "$llvm_profdata")
    gcov_arguments+=("${llvm_coverage_binaries[@]}")
    gcov_arguments+=("$merged_profile_search_path")
    ;;
  gcov)
    ctest --preset coverage --no-tests=error
    if [[ -n "${BTE_GCOV_EXECUTABLE:-}" ]]; then
      gcov_arguments+=(--gcov-executable "$BTE_GCOV_EXECUTABLE")
    elif [[ "$operating_system" == "Darwin" ]]; then
      gcov_arguments+=(--gcov-executable "xcrun llvm-cov gcov")
      # llvm-cov gcov can emit overflowed hit counts that gcovr misclassifies.
      gcov_arguments+=(
        --gcov-ignore-parse-errors suspicious_hits.warn_once_per_file
        --gcov-ignore-parse-errors negative_hits.warn_once_per_file
      )
    fi
    ;;
  *)
    echo "Coverage configuration did not declare a supported format: ${coverage_format:-unset}" >&2
    exit 2
    ;;
esac

report_directory="Output/CoverageReport"
cmake -E make_directory "$report_directory"

"$quality_python" -m gcovr \
  --root . \
  --filter 'Src/' \
  --exclude 'Output/' \
  --merge-mode-functions merge-use-line-min \
  --decisions \
  --cobertura "$report_directory/coverage.xml" \
  --json "$report_directory/coverage.json" \
  --markdown-summary "$report_directory/summary.md" \
  --html-details "$report_directory/index.html" \
  "${gcov_arguments[@]}"

if [[ "$coverage_format" == "llvm-source-based" ]]; then
  merged_line_report="Output/coverage/coverage-llvm-lines.json"
  "$quality_python" Tools/MergeLlvmLineCoverage.py \
    --root . \
    --gcovr-json "$report_directory/coverage.json" \
    --llvm-lcov "Output/coverage/coverage.lcov" \
    --output "$merged_line_report"

  # gcovr's LLVM segment merge can leave executed source lines at count zero.
  # Re-render every report from the merged line counts and gcovr's original
  # branch/decision records so all report formats describe the same data.
  "$quality_python" -m gcovr \
    --root . \
    --filter 'Src/' \
    --exclude 'Output/' \
    --merge-mode-functions merge-use-line-min \
    --decisions \
    --json-add-tracefile "$merged_line_report" \
    --cobertura "$report_directory/coverage.xml" \
    --json "$report_directory/coverage.json" \
    --markdown-summary "$report_directory/summary.md" \
    --html-details "$report_directory/index.html"
fi

"$diff_cover" "$report_directory/coverage.xml" --compare-branch="$coverage_base" --fail-under=98
"$quality_python" Tools/CheckDiffBranchCoverage.py \
  "$report_directory/coverage.json" \
  --base "$coverage_base" \
  --head "$head" \
  --fail-under 90

echo "Quality checks passed. Coverage report: $report_directory/index.html"
