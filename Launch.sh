#!/usr/bin/env bash
# Rebuild the warning-clean Qt desktop application and launch it.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "$ROOT"

if [[ -n "${BTE_DATA_STORE:-}" && -z "${BTE_DATA_SNAPSHOT_ID:-}" ]] ||
  [[ -z "${BTE_DATA_STORE:-}" && -n "${BTE_DATA_SNAPSHOT_ID:-}" ]]; then
  echo "BTE_DATA_STORE and BTE_DATA_SNAPSHOT_ID must be set together" >&2
  exit 2
fi
if [[ -n "${BTE_DATA_SNAPSHOT_ID:-}" &&
  ! "$BTE_DATA_SNAPSHOT_ID" =~ ^[0-9a-f]{64}$ ]]; then
  echo "BTE_DATA_SNAPSHOT_ID must be 64 lowercase hex" >&2
  exit 2
fi
if [[ -n "${BTE_DATA_STORE:-}" &&
  ! -f "$BTE_DATA_STORE/Snapshots/$BTE_DATA_SNAPSHOT_ID/Manifest.btesnapshot" ]]; then
  echo "snapshot manifest does not exist in BTE_DATA_STORE" >&2
  exit 2
fi

cmake_arguments=(
  --preset qt-dev
  -DBTE_BUILD_TESTS=ON
  -DCMAKE_COMPILE_WARNING_AS_ERROR=ON
)
if [[ "$(uname -s)" == "Darwin" && "$(uname -m)" == "arm64" ]]; then
  runtime_artifacts_dir="${BTE_PYTHON_RUNTIME_ARTIFACTS_DIR:-$ROOT/Output/PythonRuntimeArtifacts}"
  cmake_arguments+=(
    -DBTE_BUNDLE_MANAGED_PYTHON_RUNTIME=ON
    "-DBTE_PYTHON_RUNTIME_ARTIFACTS_DIR=$runtime_artifacts_dir"
  )
fi
cmake "${cmake_arguments[@]}"
cmake --build --preset qt-dev --parallel

market_database="${BTE_MARKET_UPDATE_DB:-$ROOT/StockData/MarketData.duckdb}"
if [[ -z "${BTE_DATA_STORE:-}" && -f "$market_database" ]]; then
  export BTE_DATA_STORE="$ROOT/Output/DevData"
  BTE_DATA_SNAPSHOT_ID=""
  pointer="$BTE_DATA_STORE/CurrentMixedSnapshot"
  if [[ -f "$pointer" ]]; then
    candidate="$(head -c 128 "$pointer")"
    if [[ "$candidate" =~ ^[0-9a-f]{64}$ &&
          -f "$BTE_DATA_STORE/Snapshots/$candidate/Manifest.btesnapshot" ]]; then
      BTE_DATA_SNAPSHOT_ID="$candidate"
    fi
  fi
  export BTE_DATA_SNAPSHOT_ID
fi

if [[ -z "${BTE_DATA_STORE:-}" ]]; then
  readonly EMPTY_SHA256="e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"
  readonly SNAPSHOT_BUILDER="$ROOT/Output/qt-dev/Src/Backend/Data/bte_snapshot_builder"
  export BTE_DATA_STORE="$ROOT/Output/DevData"
  default_symbols="AAPL AMD AMZN AVGO COST GOOG GOOGL INTC JPM MA META MSFT NFLX NVDA TSLA UNH V WMT XOM"
  read -r -a snapshot_symbols <<< "${BTE_DEV_SYMBOLS:-$default_symbols}"
  BTE_DATA_SNAPSHOT_ID="$("$SNAPSHOT_BUILDER" \
    "$ROOT/StockData/Extracted" \
    "$BTE_DATA_STORE" \
    "$EMPTY_SHA256" \
    "$EMPTY_SHA256" \
    "${snapshot_symbols[@]}")"
  export BTE_DATA_SNAPSHOT_ID

  if [[ ! "$BTE_DATA_SNAPSHOT_ID" =~ ^[0-9a-f]{64}$ ]]; then
    echo "snapshot builder returned an invalid ID" >&2
    exit 2
  fi
  if [[ ! -f "$BTE_DATA_STORE/Snapshots/$BTE_DATA_SNAPSHOT_ID/Manifest.btesnapshot" ]]; then
    echo "snapshot builder did not publish the selected manifest" >&2
    exit 2
  fi
fi

if [[ -f "$market_database" ]]; then
  export BTE_MARKET_UPDATE_MODE="enabled"
  export BTE_MARKET_UPDATE_PERSIST="1"
  export BTE_MARKET_UPDATE_DB="$market_database"
  export BTE_MARKET_UPDATE_ROOT="${BTE_MARKET_UPDATE_ROOT:-$ROOT}"
  export BTE_MARKET_UPDATE_PYTHON="${BTE_MARKET_UPDATE_PYTHON:-$ROOT/Output/MarketDataVenv/bin/python}"
  export BTE_MARKET_UPDATE_BUILDER="${BTE_MARKET_UPDATE_BUILDER:-$ROOT/Output/qt-dev/Src/Backend/Data/bte_snapshot_builder}"
else
  export BTE_MARKET_UPDATE_MODE="disabled"
fi

if [[ "$(uname -s)" == "Darwin" ]]; then
  readonly APP_BUNDLE="$ROOT/Output/qt-dev/Src/App/stockBacktester.app"
  readonly APP="$APP_BUNDLE/Contents/MacOS/stockBacktester"
else
  readonly APP="$ROOT/Output/qt-dev/Src/App/stockBacktester"
fi
if [[ ! -x "$APP" ]]; then
  echo "built application is missing or not executable: $APP" >&2
  exit 2
fi

if COMMIT="$(git -C "$ROOT" rev-parse --verify HEAD 2>/dev/null)"; then
  BRANCH="$(git -C "$ROOT" symbolic-ref --short -q HEAD 2>/dev/null || printf 'detached')"
  if STATUS="$(git -C "$ROOT" status --porcelain --untracked-files=normal 2>/dev/null)"; then
    if [[ -n "$STATUS" ]]; then
      DIRTY="yes"
    else
      DIRTY="no"
    fi
  else
    DIRTY="unknown"
  fi
else
  COMMIT="unavailable"
  BRANCH="unavailable"
  DIRTY="unknown"
fi

if command -v shasum >/dev/null 2>&1; then
  APP_DIGEST="$(shasum -a 256 "$APP")"
elif command -v sha256sum >/dev/null 2>&1; then
  APP_DIGEST="$(sha256sum "$APP")"
else
  echo "a SHA-256 checksum tool is required to identify the built app" >&2
  exit 2
fi
APP_DIGEST="${APP_DIGEST%% *}"

export BTE_LAUNCH_CHECKOUT="$ROOT"
export BTE_LAUNCH_BRANCH="$BRANCH"
export BTE_LAUNCH_COMMIT="$COMMIT"
export BTE_LAUNCH_DIRTY="$DIRTY"
export BTE_LAUNCH_APP_SHA256="$APP_DIGEST"

printf 'Checkout: %s\nBranch: %s\nCommit: %s\nDirty: %s\nApp SHA-256: %s\nSnapshot ID: %s\n' \
  "$ROOT" "$BRANCH" "$COMMIT" "$DIRTY" "$APP_DIGEST" "$BTE_DATA_SNAPSHOT_ID"
if [[ "$(uname -s)" == "Darwin" ]]; then
  exec open -n -W \
    --env "BTE_DATA_STORE=$BTE_DATA_STORE" \
    --env "BTE_DATA_SNAPSHOT_ID=$BTE_DATA_SNAPSHOT_ID" \
    --env "BTE_MARKET_UPDATE_MODE=${BTE_MARKET_UPDATE_MODE:-}" \
    --env "BTE_MARKET_UPDATE_PERSIST=${BTE_MARKET_UPDATE_PERSIST:-}" \
    --env "BTE_MARKET_UPDATE_DB=${BTE_MARKET_UPDATE_DB:-}" \
    --env "BTE_MARKET_UPDATE_ROOT=${BTE_MARKET_UPDATE_ROOT:-}" \
    --env "BTE_MARKET_UPDATE_PYTHON=${BTE_MARKET_UPDATE_PYTHON:-}" \
    --env "BTE_MARKET_UPDATE_BUILDER=${BTE_MARKET_UPDATE_BUILDER:-}" \
    --env "BTE_LAUNCH_CHECKOUT=$BTE_LAUNCH_CHECKOUT" \
    --env "BTE_LAUNCH_BRANCH=$BTE_LAUNCH_BRANCH" \
    --env "BTE_LAUNCH_COMMIT=$BTE_LAUNCH_COMMIT" \
    --env "BTE_LAUNCH_DIRTY=$BTE_LAUNCH_DIRTY" \
    --env "BTE_LAUNCH_APP_SHA256=$BTE_LAUNCH_APP_SHA256" \
    "$APP_BUNDLE"
fi
exec "$APP"
