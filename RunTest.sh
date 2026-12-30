#!/usr/bin/env bash
# Build the warning-clean Qt tree and run every registered test.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "$ROOT"

verbose=0
runtime_profile=OFF
while [[ $# -gt 0 ]]; do
  case "$1" in
    -v | --verbose)
      verbose=1
      shift
      ;;
    --managed-runtime)
      runtime_profile=ON
      shift
      ;;
    -h | --help)
      echo "Usage: $0 [-v|--verbose] [--managed-runtime] [-h|--help]"
      echo "  Runs the qt-dev configuration in Output/qt-test and the complete registered CTest suite"
      echo "  --managed-runtime enables the locked macOS Apple Silicon profile"
      exit 0
      ;;
    --)
      shift
      break
      ;;
    *)
      echo "Unknown option: $1" >&2
      echo "Usage: $0 [-v|--verbose] [--managed-runtime] [-h|--help]" >&2
      exit 1
      ;;
  esac
done

echo "Managed Python runtime: ${runtime_profile}"
test_build="$ROOT/Output/qt-test"
cmake --preset qt-dev \
  -B "$test_build" \
  -DBTE_BUILD_TESTS=ON \
  -DCMAKE_COMPILE_WARNING_AS_ERROR=ON \
  "-DBTE_BUNDLE_MANAGED_PYTHON_RUNTIME=${runtime_profile}"
cmake --build "$test_build" --parallel

if [[ "${verbose}" -eq 1 ]]; then
  ctest --test-dir "$test_build" --output-on-failure --no-tests=error --verbose
else
  ctest --test-dir "$test_build" --output-on-failure --no-tests=error
fi
