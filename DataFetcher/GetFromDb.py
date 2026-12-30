from __future__ import annotations

import argparse
import csv
import ctypes
import os
import re
import shutil
import sys
import tempfile
from contextlib import contextmanager
from pathlib import Path
from typing import Optional

if __package__:
    from .SourceManifest import (
        SOURCE_MANIFEST_NAME,
        SourceFileDeclaration,
        loadSourceManifest,
        sourceFileDeclaration,
        writeSourceManifest,
    )
else:
    from SourceManifest import (
        SOURCE_MANIFEST_NAME,
        SourceFileDeclaration,
        loadSourceManifest,
        sourceFileDeclaration,
        writeSourceManifest,
    )

if __package__:
    from .MarketDataStore import (
        BarIdentity,
        ensureHourlyBarsTable,
        hourlyBarsTableExists,
    )
else:
    from MarketDataStore import (
        BarIdentity,
        ensureHourlyBarsTable,
        hourlyBarsTableExists,
    )

# ---------------------------------------------------------------------------
# Environment variables honored by this module (see README). Shell wrappers
# may export these; ExtractFromDB.sh does not load `.env`.
# ---------------------------------------------------------------------------
_ENV_STOCK_REPO_ROOT = "STOCK_REPO_ROOT"

# Require a leading alphanumeric so lines like ".", "..", or "---" are rejected.
_SAFE_SYMBOL_PATTERN = re.compile(r"^[A-Za-z0-9][A-Za-z0-9_.-]*$")
CORE_COLUMNS = ["symbol", "ts", "open", "high", "low", "close", "volume"]
PROVENANCE_COLUMNS = ["source", "schemaName", "session", "adjustmentBasis", "ingestedAt"]
DATABASE_COLUMNS = [*CORE_COLUMNS, *PROVENANCE_COLUMNS]
IDENTITY_FIELDS = ("source", "schemaName", "session", "adjustmentBasis")


def resolveStockRepoRoot(scriptDir: Path) -> Path:
    envRoot = os.environ.get(_ENV_STOCK_REPO_ROOT, "").strip()
    if envRoot:
        root = Path(envRoot).expanduser().resolve()
        if not root.is_dir():
            raise FileNotFoundError(f"{_ENV_STOCK_REPO_ROOT} is not a directory: {root}")
        if not (root / "StockData").is_dir():
            raise FileNotFoundError(f"{_ENV_STOCK_REPO_ROOT} points to root with no StockData/ folder: {root}")
        return root
    for candidate in [scriptDir, *scriptDir.parents]:
        marker = candidate / "StockData" / "Symbols.txt"
        if marker.is_file():
            return candidate
    raise FileNotFoundError(
        "Cannot find project root (look for StockData/Symbols.txt when walking upward from "
        f"{scriptDir}). Move that file back under StockData/, or export {_ENV_STOCK_REPO_ROOT}=/abs/path/repo."
    )


_SCRIPT_DIR = Path(__file__).resolve().parent
_REPO_ROOT = resolveStockRepoRoot(_SCRIPT_DIR)
STOCK_DATA_DIR = "StockData"
DEFAULT_DB_PATH = str(_REPO_ROOT / STOCK_DATA_DIR / "MarketData.duckdb")
DEFAULT_SYMBOL_LIST = str(_REPO_ROOT / STOCK_DATA_DIR / "Symbols.txt")
DEFAULT_EXTRACT_DIR = str(_REPO_ROOT / STOCK_DATA_DIR / "Extracted")


def loadSymbols(symbolFilePath: str) -> list[str]:
    path = Path(symbolFilePath)
    if not path.is_file():
        raise FileNotFoundError(f"Symbol list not found: {path.resolve()}")
    symbols: list[str] = []
    for line in path.read_text(encoding="utf-8").splitlines():
        stripped = line.strip()
        if not stripped or stripped.startswith("#"):
            continue
        if not _SAFE_SYMBOL_PATTERN.match(stripped):
            raise ValueError(
                f"Unsafe symbol line (must start with alphanumeric; allowed chars: letters, digits, ._-): {stripped!r}"
            )
        symbols.append(stripped)
    if not symbols:
        raise ValueError(f"No symbols found in {path}")
    return symbols


def resolveExportIdentity(
    dbPath: str,
    symbols: Optional[list[str]] = None,
    provider: Optional[str] = None,
    schemaName: Optional[str] = None,
    session: Optional[str] = None,
    adjustmentBasis: Optional[str] = None,
) -> Optional[BarIdentity]:
    import duckdb

    connection = duckdb.connect(dbPath)
    try:
        if not hourlyBarsTableExists(connection):
            return None
        ensureHourlyBarsTable(connection)
        conditions: list[str] = []
        params: list[object] = []
        if symbols:
            placeholders = ",".join("?" for _ in symbols)
            conditions.append(f"symbol IN ({placeholders})")
            params.extend(symbols)
        if provider is not None:
            conditions.append("source = ?")
            params.append(provider)
        if schemaName is not None:
            conditions.append("schemaName = ?")
            params.append(schemaName)
        if session is not None:
            conditions.append("session = ?")
            params.append(session)
        if adjustmentBasis is not None:
            conditions.append("adjustmentBasis = ?")
            params.append(adjustmentBasis)
        whereClause = f"WHERE {' AND '.join(conditions)}" if conditions else ""
        rows = connection.execute(
            f"""
            SELECT DISTINCT source, schemaName, session, adjustmentBasis
            FROM hourlyBars
            {whereClause}
            ORDER BY source, schemaName, session, adjustmentBasis
            """,
            params,
        ).fetchall()
    finally:
        connection.close()

    identities = sorted(
        {
            BarIdentity(str(source), str(timeframe), str(sessionName), str(basis))
            for source, timeframe, sessionName, basis in rows
        }
    )
    if len(identities) > 1:
        raise ValueError(
            "Export selection resolves to multiple data identities: "
            f"{identities}. Select one provider, timeframe, session, and adjustment basis."
        )
    return identities[0] if identities else None


def _identityFromCsv(csvPath: Path) -> Optional[BarIdentity]:
    with csvPath.open("r", encoding="utf-8", newline="") as csvFile:
        reader = csv.DictReader(csvFile)
        columns = set(reader.fieldnames or ())
        rows = list(reader)

    if set(IDENTITY_FIELDS).issubset(columns):
        identities = {
            BarIdentity(
                row["source"],
                row["schemaName"],
                row["session"],
                row["adjustmentBasis"],
            )
            for row in rows
        }
        if len(identities) > 1:
            raise ValueError(f"Existing CSV contains multiple data identities: {csvPath}")
        return next(iter(identities), None)

    if "session" in columns or "adjustmentBasis" in columns:
        raise ValueError(f"Existing CSV has incomplete data identity metadata: {csvPath}")
    if "source" not in columns:
        return None
    if "schemaName" not in columns:
        raise ValueError(f"Existing CSV has incomplete provider provenance: {csvPath}")
    if any(row.get("source") != "databento" for row in rows):
        raise ValueError(
            f"Existing CSV provider provenance is incomplete or unsupported: {csvPath}"
        )

    identities = {
        BarIdentity(row["source"], row["schemaName"], "all", "raw")
        for row in rows
    }
    if len(identities) > 1:
        raise ValueError(f"Existing CSV contains multiple data identities: {csvPath}")
    return next(iter(identities), None)


def _validateCsvIdentity(csvPath: Path, identity: BarIdentity) -> None:
    if not csvPath.is_file():
        return
    existingIdentity = _identityFromCsv(csvPath)
    if existingIdentity is None and identity.provider == "yahoo":
        raise ValueError(
            "Existing CSV provenance cannot be verified from the CSV or the V1 "
            f"timeframe/hash manifest: {csvPath}. Use a clean output directory."
        )
    if existingIdentity is not None and existingIdentity != identity:
        raise ValueError(
            f"Existing CSV identity {existingIdentity} does not match selected identity "
            f"{identity}: {csvPath}"
        )


def _validateOutputDirectoryIdentity(
    outputDirectory: Path,
    identity: BarIdentity,
) -> None:
    if not outputDirectory.is_dir():
        return
    for csvPath in sorted(outputDirectory.glob("*.csv")):
        _validateCsvIdentity(csvPath, identity)


def _pathIsWithin(path: Path, directory: Path) -> bool:
    resolvedPath = path.resolve()
    resolvedDirectory = directory.resolve()
    return resolvedPath == resolvedDirectory or resolvedDirectory in resolvedPath.parents


def validateExportFilenames(symbols: list[str], outputDirectory: Path) -> None:
    requested: dict[str, str] = {}
    for symbol in symbols:
        filename = f"{symbol.replace('.', '_')}.csv".casefold()
        if filename in requested:
            raise ValueError(f"Symbols {requested[filename]!r} and {symbol!r} cause an export filename collision")
        requested[filename] = symbol

    if not outputDirectory.exists():
        return
    for path in outputDirectory.iterdir():
        symbol = requested.get(path.name.casefold())
        if symbol is None:
            continue
        if path.name != f"{symbol.replace('.', '_')}.csv":
            raise ValueError(f"Export filename collision: existing CSV filename differs only by case: {path}")
        if not path.is_file() or path.is_symlink():
            raise ValueError(f"Existing CSV path is not a regular file: {path}")
        with path.open(encoding="utf-8", newline="") as source:
            rows = csv.DictReader(source)
            if rows.fieldnames is None or "symbol" not in rows.fieldnames:
                raise ValueError(f"Existing CSV lacks symbol identity: {path}")
            identities = {row["symbol"] for row in rows}
        if identities != {symbol}:
            raise ValueError(f"Export filename collision: existing CSV identity conflicts with {symbol!r}: {path}")


@contextmanager
def _exportLock(parent: Path):
    if os.name != "posix":
        raise RuntimeError("Atomic extract publication requires a supported POSIX host")
    import fcntl

    descriptor = os.open(parent, os.O_RDONLY)
    try:
        fcntl.flock(descriptor, fcntl.LOCK_EX)
        yield
    finally:
        fcntl.flock(descriptor, fcntl.LOCK_UN)
        os.close(descriptor)


def _publishGeneration(staged: Path, destination: Path) -> None:
    if not destination.exists():
        os.replace(staged, destination)
        return
    library = ctypes.CDLL(None, use_errno=True)
    sourceBytes = os.fsencode(staged)
    destinationBytes = os.fsencode(destination)
    if sys.platform == "darwin" and hasattr(library, "renamex_np"):
        operation = library.renamex_np
        operation.argtypes = [ctypes.c_char_p, ctypes.c_char_p, ctypes.c_uint]
        result = operation(sourceBytes, destinationBytes, 2)
    elif sys.platform.startswith("linux") and hasattr(library, "renameat2"):
        operation = library.renameat2
        operation.argtypes = [ctypes.c_int, ctypes.c_char_p, ctypes.c_int, ctypes.c_char_p, ctypes.c_uint]
        result = operation(-100, sourceBytes, -100, destinationBytes, 2)
    else:
        raise RuntimeError("Atomic directory exchange is unavailable on this host")
    if result != 0:
        error = ctypes.get_errno()
        raise OSError(error, os.strerror(error), str(destination))


def exportDuckdbToCsv(
    dbPath: str,
    outputCsvPath: str,
    symbol: Optional[str] = None,
    schemaName: Optional[str] = None,
    startTs: Optional[str] = None,
    endTs: Optional[str] = None,
    includeProvenance: bool = False,
    identity: Optional[BarIdentity] = None,
    provider: Optional[str] = None,
    session: Optional[str] = None,
    adjustmentBasis: Optional[str] = None,
) -> tuple[int, str]:
    """Export one selected data identity to CSV with deterministic UTC timestamps."""
    import duckdb
    import pandas as pd

    selectedIdentity = identity or resolveExportIdentity(
        dbPath,
        [symbol] if symbol is not None else None,
        provider,
        schemaName,
        session,
        adjustmentBasis,
    )
    if selectedIdentity is not None:
        requestedFilters = (
            ("provider", provider, selectedIdentity.provider),
            ("schemaName", schemaName, selectedIdentity.schemaName),
            ("session", session, selectedIdentity.session),
            ("adjustmentBasis", adjustmentBasis, selectedIdentity.adjustmentBasis),
        )
        for name, requested, resolved in requestedFilters:
            if requested is not None and requested != resolved:
                raise ValueError(
                    f"Requested {name} {requested!r} does not match selected data identity {resolved!r}"
                )
        if selectedIdentity.provider == "yahoo" and not includeProvenance:
            raise ValueError(
                "Yahoo exports require --include-provenance because the V1 source "
                "manifest stores only timeframe and CSV hash"
            )

    conditions: list[str] = []
    params: list[object] = []
    if symbol is not None:
        conditions.append("symbol = ?")
        params.append(symbol)
    if selectedIdentity is not None:
        conditions.extend(
            [
                "source = ?",
                "schemaName = ?",
                "session = ?",
                "adjustmentBasis = ?",
            ]
        )
        params.extend(
            [
                selectedIdentity.provider,
                selectedIdentity.schemaName,
                selectedIdentity.session,
                selectedIdentity.adjustmentBasis,
            ]
        )
    else:
        if provider is not None:
            conditions.append("source = ?")
            params.append(provider)
        if schemaName is not None:
            conditions.append("schemaName = ?")
            params.append(schemaName)
        if session is not None:
            conditions.append("session = ?")
            params.append(session)
        if adjustmentBasis is not None:
            conditions.append("adjustmentBasis = ?")
            params.append(adjustmentBasis)
    if startTs:
        conditions.append("ts >= CAST(? AS TIMESTAMPTZ)")
        params.append(startTs)
    if endTs:
        conditions.append("ts <= CAST(? AS TIMESTAMPTZ)")
        params.append(endTs)
    whereClause = f"WHERE {' AND '.join(conditions)}" if conditions else ""

    connection = duckdb.connect(dbPath)
    try:
        if hourlyBarsTableExists(connection):
            ensureHourlyBarsTable(connection)
            frame = connection.execute(
                f"""
                SELECT {", ".join(DATABASE_COLUMNS)}
                FROM hourlyBars
                {whereClause}
                ORDER BY symbol, ts
                """,
                params,
            ).df()
        else:
            frame = pd.DataFrame(columns=DATABASE_COLUMNS)
        if selectedIdentity is not None and selectedIdentity.provider == "yahoo" and not frame.empty:
            if __package__:
                from .YahooSplitEvents import loadSplitObservations
            else:
                from YahooSplitEvents import loadSplitObservations
            observations = {name: loadSplitObservations(connection, str(name)) for name in frame["symbol"].unique()}
            frame["splitEventInfo"] = frame["symbol"].map(observations)
    finally:
        connection.close()

    resolvedSchemaName = (
        selectedIdentity.schemaName
        if selectedIdentity is not None
        else (schemaName or "")
    )
    for column in ("ts", "ingestedAt"):
        if column in frame.columns and len(frame) > 0:
            frame[column] = pd.to_datetime(frame[column], utc=True)

    columns = list(CORE_COLUMNS)
    if includeProvenance:
        columns += PROVENANCE_COLUMNS
    if "splitEventInfo" in frame.columns:
        columns.append("splitEventInfo")
    frame = frame[columns]

    outPath = Path(outputCsvPath)
    if selectedIdentity is not None:
        _validateCsvIdentity(outPath, selectedIdentity)
    rowCount = len(frame)
    if rowCount == 0:
        print(f"No rows for target filter; skipped writing: {outputCsvPath}")
        return 0, resolvedSchemaName

    outPath.parent.mkdir(parents=True, exist_ok=True)
    frame.to_csv(outputCsvPath, index=False)
    print(f"Exported {rowCount} rows from DuckDB to CSV: {outputCsvPath}")
    if not resolvedSchemaName:
        raise ValueError(f"Cannot determine source timeframe for exported CSV: {outputCsvPath}")
    return rowCount, resolvedSchemaName


def parseArgs() -> argparse.Namespace:
    parser = argparse.ArgumentParser(
        description="Export OHLCV bars from DuckDB to one CSV per symbol (interval is stored in schemaName column)."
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
    parser.add_argument(
        "--out-dir",
        default=DEFAULT_EXTRACT_DIR,
        help=f"Directory for CSV files (default: {DEFAULT_EXTRACT_DIR})",
    )
    parser.add_argument(
        "--schema-name",
        default=None,
        metavar="NAME",
        help=(
            "Only export rows with this schemaName (e.g. ohlcv-1h). "
            "If omitted and a symbol stores rows under multiple schemas, the export errors out."
        ),
    )
    parser.add_argument(
        "--provider",
        "--source",
        dest="provider",
        choices=("databento", "yahoo"),
        default=None,
        help="Select one stored provider identity; required when the selection is ambiguous.",
    )
    parser.add_argument(
        "--session",
        choices=("all", "regular"),
        default=None,
        help="Select one session identity (Yahoo hourly bars use regular).",
    )
    parser.add_argument(
        "--adjustment-basis",
        choices=("raw", "unknown"),
        default=None,
        help="Select the recorded price adjustment basis (raw or unknown).",
    )
    parser.add_argument(
        "--include-provenance",
        action="store_true",
        help="Include source, schemaName, session, adjustmentBasis, and ingestedAt columns.",
    )
    return parser.parse_args()


def main() -> None:
    args = parseArgs()
    symbols = loadSymbols(args.symbol_file)
    if not Path(args.db_path).is_file():
        raise FileNotFoundError(f"DuckDB not found: {args.db_path}")

    outputDirectory = Path(args.out_dir).absolute()
    outputDirectory.parent.mkdir(parents=True, exist_ok=True)
    with _exportLock(outputDirectory.parent):
        if outputDirectory.is_symlink() or (outputDirectory.exists() and not outputDirectory.is_dir()):
            raise ValueError(f"Extract destination is not a regular directory: {outputDirectory}")
        validateExportFilenames(symbols, outputDirectory)
        identity = resolveExportIdentity(
            args.db_path, symbols, getattr(args, "provider", None),
            args.schema_name, getattr(args, "session", None),
            getattr(args, "adjustment_basis", None),
        )
        if identity is None:
            print("No DuckDB rows match; previous generation retained", file=sys.stderr)
            raise SystemExit(2)
        if identity.provider == "yahoo":
            if not args.include_provenance:
                raise ValueError("Yahoo exports require --include-provenance")
            if _pathIsWithin(outputDirectory, _REPO_ROOT / STOCK_DATA_DIR / "Extracted"):
                raise ValueError("Yahoo exports cannot target project-managed StockData/Extracted snapshot input")
        _validateOutputDirectoryIdentity(outputDirectory, identity)
        staged = Path(tempfile.mkdtemp(prefix=f".{outputDirectory.name}.generation-", dir=outputDirectory.parent))
        try:
            if outputDirectory.exists():
                shutil.copytree(outputDirectory, staged, dirs_exist_ok=True, symlinks=True)
            _writeGeneration(args, symbols, staged, identity)
            _publishGeneration(staged, outputDirectory)
        finally:
            shutil.rmtree(staged, ignore_errors=True)
    print(f"Published source generation: {outputDirectory}")
    print(f"DuckDB source: {args.db_path}")


def _writeGeneration(args: argparse.Namespace, symbols: list[str], outputDirectory: Path,
                     identity: BarIdentity) -> None:
    provider = getattr(args, "provider", None)
    session = getattr(args, "session", None)
    adjustmentBasis = getattr(args, "adjustment_basis", None)
    includeProvenance = args.include_provenance
    print(f"Extracting {len(symbols)} symbol(s) to a staged generation")
    emptySymbols: list[str] = []
    existingManifest = loadSourceManifest(outputDirectory / SOURCE_MANIFEST_NAME)
    previousDeclarations = {
        declaration.filename: declaration for declaration in existingManifest or ()
    }
    exportedDeclarations: dict[str, SourceFileDeclaration] = {}
    for symbol in symbols:
        safeName = symbol.replace(".", "_")
        outPath = outputDirectory / f"{safeName}.csv"
        rowCount, timeframe = exportDuckdbToCsv(
            dbPath=args.db_path,
            outputCsvPath=str(outPath),
            symbol=symbol,
            schemaName=args.schema_name,
            includeProvenance=includeProvenance,
            identity=identity,
            provider=provider,
            session=session,
            adjustmentBasis=adjustmentBasis,
        )
        if rowCount == 0:
            emptySymbols.append(symbol)
            continue
        declaration = sourceFileDeclaration(outPath, timeframe)
        exportedDeclarations[declaration.filename] = declaration

    if emptySymbols:
        print("WARNING: no rows for requested symbol(s); previous generation retained: " +
              ", ".join(emptySymbols), file=sys.stderr)
        raise SystemExit(2)

    declarations: list[SourceFileDeclaration] = []
    for csvPath in sorted(outputDirectory.glob("*.csv")):
        declaration = exportedDeclarations.get(csvPath.name)
        if declaration is not None:
            declarations.append(declaration)
            continue
        previousDeclaration = previousDeclarations.get(csvPath.name)
        if previousDeclaration is None:
            raise ValueError(
                "Cannot write a complete source manifest because an existing "
                f"CSV was not exported and has no prior timeframe declaration: {csvPath}"
            )
        currentDeclaration = sourceFileDeclaration(csvPath, previousDeclaration.timeframe)
        if currentDeclaration.sha256 != previousDeclaration.sha256:
            raise ValueError(
                "Cannot retain a stale source declaration because its CSV "
                f"changed without re-export: {csvPath}"
            )
        declarations.append(previousDeclaration)
    writeSourceManifest(outputDirectory, declarations)



if __name__ == "__main__":
    main()