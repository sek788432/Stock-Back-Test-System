from __future__ import annotations

import argparse
import os
import re
import sys
from pathlib import Path

import numpy as np
import pandas as pd
import yfinance as yf

if __package__:
    from .MarketDataStore import YAHOO_IDENTITY, saveBarsToDuckdb
    from .YahooSplitEvents import saveSplitObservation, splitObservation
else:
    from MarketDataStore import YAHOO_IDENTITY, saveBarsToDuckdb
    from YahooSplitEvents import saveSplitObservation, splitObservation


_ENV_STOCK_REPO_ROOT = "STOCK_REPO_ROOT"
_SAFE_SYMBOL_PATTERN = re.compile(r"^[A-Za-z0-9][A-Za-z0-9_.-]*$")
_SCRIPT_DIR = Path(__file__).resolve().parent


def resolveStockRepoRoot(scriptDir: Path) -> Path:
    envRoot = os.environ.get(_ENV_STOCK_REPO_ROOT, "").strip()
    if envRoot:
        root = Path(envRoot).expanduser().resolve()
        if not root.is_dir():
            raise FileNotFoundError(f"{_ENV_STOCK_REPO_ROOT} is not a directory: {root}")
        if not (root / "StockData").is_dir():
            raise FileNotFoundError(
                f"{_ENV_STOCK_REPO_ROOT} points to root with no StockData/ folder: {root}"
            )
        return root
    for candidate in [scriptDir, *scriptDir.parents]:
        if (candidate / "StockData" / "Symbols.txt").is_file():
            return candidate
    raise FileNotFoundError(
        "Cannot find project root by walking upward from "
        f"{scriptDir}; set {_ENV_STOCK_REPO_ROOT} to the repository root."
    )


_REPO_ROOT = resolveStockRepoRoot(_SCRIPT_DIR)
DEFAULT_DB_PATH = str(_REPO_ROOT / "StockData" / "MarketData.duckdb")
DEFAULT_SYMBOL_LIST = str(_REPO_ROOT / "StockData" / "Symbols.txt")


def parseWindowBounds(startTs: str, endTs: str) -> tuple[pd.Timestamp, pd.Timestamp]:
    try:
        windowStart = pd.Timestamp(startTs)
        windowEnd = pd.Timestamp(endTs)
    except (TypeError, ValueError) as error:
        raise ValueError("Start and end must be valid ISO-8601 timestamps") from error
    if pd.isna(windowStart) or pd.isna(windowEnd):
        raise ValueError("Start and end must be valid ISO-8601 timestamps")
    if windowStart.tzinfo is None:
        windowStart = windowStart.tz_localize("UTC")
    else:
        windowStart = windowStart.tz_convert("UTC")
    if windowEnd.tzinfo is None:
        windowEnd = windowEnd.tz_localize("UTC")
    else:
        windowEnd = windowEnd.tz_convert("UTC")
    if windowEnd <= windowStart:
        raise ValueError("End timestamp must be later than start timestamp")
    return windowStart, windowEnd


def _validateYahooOhlc(frame: pd.DataFrame) -> None:
    if frame.empty:
        return
    priceColumns = ["open", "high", "low", "close"]
    if not np.isfinite(frame[priceColumns + ["volume"]].to_numpy(dtype="float64")).all():
        raise ValueError("Yahoo bars contain missing or non-finite OHLCV values")
    if (frame[priceColumns] <= 0).any(axis=None):
        raise ValueError("Yahoo bars contain non-positive OHLC prices")
    if (frame["volume"] < 0).any():
        raise ValueError("Yahoo bars contain negative volume")
    rowMax = frame[["open", "close", "low"]].max(axis=1)
    rowMin = frame[["open", "close", "high"]].min(axis=1)
    if ((frame["high"] < rowMax) | (frame["low"] > rowMin)).any():
        raise ValueError("Yahoo bars contain OHLC range violations")


def normalizeYahooFrame(
    rawFrame: pd.DataFrame,
    symbol: str,
    startTs: str,
    endTs: str,
) -> pd.DataFrame:
    windowStart, windowEnd = parseWindowBounds(startTs, endTs)
    outputColumns = ["symbol", "ts", "open", "high", "low", "close", "volume"]
    if not isinstance(rawFrame, pd.DataFrame):
        raise TypeError("Yahoo history response must be a pandas DataFrame")
    if rawFrame.empty:
        return pd.DataFrame(columns=outputColumns)
    if isinstance(rawFrame.columns, pd.MultiIndex):
        raise ValueError("Yahoo history response must contain one symbol per request")

    sourceColumns: dict[str, str] = {}
    for column in rawFrame.columns:
        if not isinstance(column, str):
            raise ValueError(f"Unexpected Yahoo column name: {column!r}")
        key = column.strip().lower()
        if key in sourceColumns:
            raise ValueError(f"Duplicate Yahoo column: {column!r}")
        sourceColumns[key] = column
    requiredColumns = ("open", "high", "low", "close", "volume")
    missingColumns = [name for name in requiredColumns if name not in sourceColumns]
    if missingColumns:
        raise ValueError(f"Yahoo history is missing required columns: {missingColumns}")

    try:
        sourceIndex = pd.DatetimeIndex(rawFrame.index)
    except (TypeError, ValueError) as error:
        raise ValueError("Yahoo history index must contain timestamps") from error
    if sourceIndex.tz is None:
        raise ValueError("Yahoo history index must be timezone-aware")
    if sourceIndex.has_duplicates:
        raise ValueError("Yahoo history contains duplicate timestamps")

    utcIndex = sourceIndex.tz_convert("UTC")
    insideWindow = (utcIndex >= windowStart) & (utcIndex < windowEnd)
    if not insideWindow.any():
        return pd.DataFrame(columns=outputColumns)
    rowPositions = np.flatnonzero(insideWindow)
    selectedIndex = utcIndex[insideWindow]
    localIndex = selectedIndex.tz_convert("America/New_York")
    minuteOfDay = localIndex.hour * 60 + localIndex.minute
    if (
        (localIndex.weekday >= 5).any()
        or (minuteOfDay < 570).any()
        or (minuteOfDay >= 960).any()
    ):
        raise ValueError("Yahoo history contains bars outside the US regular session")
    if (
        (localIndex.minute != 30).any()
        or (localIndex.second != 0).any()
        or (localIndex.microsecond != 0).any()
        or (localIndex.nanosecond != 0).any()
    ):
        raise ValueError("Yahoo hourly bars must retain their half-hour session labels")

    selected = rawFrame.iloc[rowPositions]
    frame = pd.DataFrame(
        {
            name: pd.to_numeric(selected[sourceColumns[name]], errors="coerce").to_numpy()
            for name in requiredColumns
        }
    )
    frame.insert(0, "ts", selectedIndex)
    frame.insert(0, "symbol", symbol)
    _validateYahooOhlc(frame)
    priceColumns = ["open", "high", "low", "close"]
    frame[priceColumns] = frame[priceColumns].round(9)
    frame["volume"] = frame["volume"].round(6)
    _validateYahooOhlc(frame)
    return frame[outputColumns].sort_values("ts", kind="stable").reset_index(drop=True)


def fetchYahooSymbol(
    symbol: str,
    startTs: str,
    endTs: str,
) -> pd.DataFrame:
    windowStart, windowEnd = parseWindowBounds(startTs, endTs)
    yf.config.debug.hide_exceptions = False
    ticker = yf.Ticker(symbol)
    rawFrame = ticker.history(
        start=windowStart.to_pydatetime(),
        end=windowEnd.to_pydatetime(),
        interval="1h",
        prepost=False,
        auto_adjust=False,
        back_adjust=False,
        repair=False,
        actions=True,
        rounding=False,
        timeout=30,
    )
    frame = normalizeYahooFrame(rawFrame, symbol, startTs, endTs)
    frame.attrs["splitEventInfo"] = splitObservation(ticker, rawFrame, startTs, endTs)
    return frame


def loadSymbols(symbolFilePath: str) -> list[str]:
    path = Path(symbolFilePath)
    if not path.is_file():
        raise FileNotFoundError(f"Symbol list not found: {path.resolve()}")
    symbols: list[str] = []
    for line in path.read_text(encoding="utf-8").splitlines():
        stripped = line.strip()
        if not stripped or stripped.startswith("#"):
            continue
        if not _SAFE_SYMBOL_PATTERN.fullmatch(stripped):
            raise ValueError(f"Unsafe symbol line: {stripped!r}")
        symbols.append(stripped)
    if not symbols:
        raise ValueError(f"No symbols found in {path}")
    return symbols


def fetchAndStoreSymbols(
    symbols: list[str],
    startTs: str,
    endTs: str,
    dbPath: str,
) -> tuple[int, list[str]]:
    totalRows = 0
    emptySymbols: list[str] = []
    for symbol in symbols:
        frame = fetchYahooSymbol(symbol, startTs, endTs)
        if frame.empty:
            emptySymbols.append(symbol)
            print(f"No Yahoo hourly bars returned for {symbol} in the requested window.")
            continue
        stats = saveBarsToDuckdb(frame, dbPath, YAHOO_IDENTITY)
        saveSplitObservation(dbPath, symbol, frame.attrs.get("splitEventInfo", "state=unavailable;coverage=unverified;reason=not-checked"))
        totalRows += len(frame)
        print(
            f"{symbol}: received {len(frame):,} row(s), "
            f"added {stats['newKeyCount']:,} new key(s), "
            f"updated {stats['incomingRows'] - stats['newKeyCount']:,}."
        )
    return totalRows, emptySymbols


def parseArgs(argv: list[str] | None = None) -> argparse.Namespace:
    parser = argparse.ArgumentParser(
        description=(
            "Fetch regular-session Yahoo hourly OHLCV bars with unknown "
            "split-adjustment provenance into the developer DuckDB store."
        )
    )
    parser.add_argument(
        "--symbol-file",
        default=DEFAULT_SYMBOL_LIST,
        help=f"Path to symbol list (default: {DEFAULT_SYMBOL_LIST})",
    )
    parser.add_argument(
        "--db-path",
        default=DEFAULT_DB_PATH,
        help=f"DuckDB file (default: {DEFAULT_DB_PATH})",
    )
    parser.add_argument("--start-ts", required=True, help="Inclusive ISO-8601 start timestamp")
    parser.add_argument("--end-ts", required=True, help="Exclusive ISO-8601 end timestamp")
    return parser.parse_args(argv)


def main(argv: list[str] | None = None) -> None:
    args = parseArgs(argv)
    startUtc, endUtc = parseWindowBounds(args.start_ts, args.end_ts)
    symbols = loadSymbols(args.symbol_file)
    print(
        f"Yahoo Finance: {len(symbols)} symbol(s), interval=1h, session=regular, "
        f"adjustment=unknown, window={startUtc.isoformat()} to {endUtc.isoformat()}"
    )
    totalRows, emptySymbols = fetchAndStoreSymbols(
        symbols,
        args.start_ts,
        args.end_ts,
        args.db_path,
    )
    if emptySymbols:
        print(
            "WARNING: no Yahoo hourly rows for: " + ", ".join(emptySymbols),
            file=sys.stderr,
        )
    if totalRows == 0:
        print("No Yahoo hourly bars were written.")
        raise SystemExit(2)
    print(f"Yahoo bars fetched: {totalRows:,}")
    print(f"DuckDB written: {args.db_path}")


if __name__ == "__main__":
    main()
