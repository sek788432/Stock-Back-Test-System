from __future__ import annotations

from dataclasses import dataclass
import os
from pathlib import Path
from typing import TYPE_CHECKING, Any

if TYPE_CHECKING:
    import duckdb
    import pandas as pd

if __package__:
    from .SourceManifest import SUPPORTED_TIMEFRAMES
else:
    from SourceManifest import SUPPORTED_TIMEFRAMES


TABLE_NAME = "hourlyBars"
LEGACY_COLUMNS = (
    "symbol",
    "ts",
    "open",
    "high",
    "low",
    "close",
    "volume",
    "source",
    "schemaName",
    "ingestedAt",
)
IDENTITY_COLUMNS = (
    "symbol",
    "ts",
    "open",
    "high",
    "low",
    "close",
    "volume",
    "source",
    "schemaName",
    "session",
    "adjustmentBasis",
    "ingestedAt",
)
PRIMARY_KEY = (
    "symbol",
    "ts",
    "source",
    "schemaName",
    "session",
    "adjustmentBasis",
)
BAR_COLUMNS = ("symbol", "ts", "open", "high", "low", "close", "volume")


@dataclass(frozen=True, order=True)
class BarIdentity:
    provider: str
    schemaName: str
    session: str
    adjustmentBasis: str

    def __post_init__(self) -> None:
        if self.provider not in {"databento", "yahoo"}:
            raise ValueError(f"Unsupported provider: {self.provider!r}")
        if self.schemaName not in SUPPORTED_TIMEFRAMES:
            raise ValueError(f"Unsupported bar timeframe: {self.schemaName!r}")
        if self.provider == "databento":
            if self.session != "all":
                raise ValueError("Databento identity requires session='all'")
            if self.adjustmentBasis != "raw":
                raise ValueError("Databento identity requires adjustmentBasis='raw'")
            return
        if (
            self.schemaName != "ohlcv-1h"
            or self.session not in {"regular", "all"}
            or self.adjustmentBasis != "unknown"
        ):
            raise ValueError(
                "Yahoo identity must be ohlcv-1h, regular or all session, and unknown adjustment basis"
            )


YAHOO_IDENTITY = BarIdentity("yahoo", "ohlcv-1h", "regular", "unknown")


def databentoIdentity(schemaName: str) -> BarIdentity:
    return BarIdentity("databento", schemaName, "all", "raw")


def _tableInfo(connection: duckdb.DuckDBPyConnection) -> list[tuple[Any, ...]]:
    return connection.execute(f"PRAGMA table_info('{TABLE_NAME}')").fetchall()


def hourlyBarsTableExists(connection: duckdb.DuckDBPyConnection) -> bool:
    return bool(
        connection.execute(
            """
            SELECT COUNT(*)
            FROM information_schema.tables
            WHERE table_schema = 'main' AND table_name = ?
            """,
            [TABLE_NAME],
        ).fetchone()[0]
    )


def _primaryKey(tableInfo: list[tuple[Any, ...]]) -> tuple[str, ...]:
    keyedColumns = sorted(
        ((int(row[5]), str(row[1])) for row in tableInfo if int(row[5]) > 0),
        key=lambda entry: entry[0],
    )
    return tuple(column for _, column in keyedColumns)


def _createIdentityTable(
    connection: duckdb.DuckDBPyConnection,
    tableName: str = TABLE_NAME,
) -> None:
    if tableName not in {TABLE_NAME, "hourlyBars_identity_migration"}:
        raise ValueError(f"Unsupported internal table name: {tableName!r}")
    connection.execute(
        f"""
        CREATE TABLE {tableName} (
            symbol TEXT NOT NULL,
            ts TIMESTAMPTZ NOT NULL,
            open DOUBLE NOT NULL,
            high DOUBLE NOT NULL,
            low DOUBLE NOT NULL,
            close DOUBLE NOT NULL,
            volume DOUBLE NOT NULL,
            source TEXT NOT NULL,
            schemaName TEXT NOT NULL,
            session TEXT NOT NULL,
            adjustmentBasis TEXT NOT NULL,
            ingestedAt TIMESTAMPTZ NOT NULL,
            PRIMARY KEY(symbol, ts, source, schemaName, session, adjustmentBasis)
        )
        """
    )


def _migrateLegacyTable(
    connection: duckdb.DuckDBPyConnection,
    tableInfo: list[tuple[Any, ...]],
) -> None:
    import duckdb

    columns = tuple(str(row[1]) for row in tableInfo)
    if columns != LEGACY_COLUMNS or _primaryKey(tableInfo) != (
        "symbol",
        "ts",
        "source",
        "schemaName",
    ):
        raise ValueError(
            "Unsupported legacy hourlyBars schema; refusing to infer missing data identity"
        )

    sources = {
        str(row[0])
        for row in connection.execute("SELECT DISTINCT source FROM hourlyBars").fetchall()
    }
    unsupportedSources = sorted(sources - {"databento"})
    if unsupportedSources:
        raise ValueError(
            "Legacy hourlyBars cannot infer provenance for provider(s): "
            + ", ".join(unsupportedSources)
        )

    connection.execute("BEGIN TRANSACTION")
    try:
        _createIdentityTable(connection, "hourlyBars_identity_migration")
        connection.execute(
            """
            INSERT INTO hourlyBars_identity_migration (
                symbol, ts, open, high, low, close, volume, source,
                schemaName, session, adjustmentBasis, ingestedAt
            )
            SELECT
                symbol, ts, open, high, low, close, volume, source,
                schemaName, 'all', 'raw', ingestedAt
            FROM hourlyBars
            """
        )
        connection.execute("DROP TABLE hourlyBars")
        connection.execute(
            "ALTER TABLE hourlyBars_identity_migration RENAME TO hourlyBars"
        )
        connection.execute("COMMIT")
    except Exception:
        try:
            connection.execute("ROLLBACK")
        except duckdb.Error:
            pass
        raise


def ensureHourlyBarsTable(connection: duckdb.DuckDBPyConnection) -> None:
    if not hourlyBarsTableExists(connection):
        _createIdentityTable(connection)
        return

    tableInfo = _tableInfo(connection)
    columns = tuple(str(row[1]) for row in tableInfo)
    if columns == LEGACY_COLUMNS:
        _migrateLegacyTable(connection, tableInfo)
        tableInfo = _tableInfo(connection)
        columns = tuple(str(row[1]) for row in tableInfo)
    if columns != IDENTITY_COLUMNS or _primaryKey(tableInfo) != PRIMARY_KEY:
        raise ValueError(
            "Unsupported hourlyBars schema; refusing to drop or infer data identity"
        )

    identities = connection.execute(
        "SELECT DISTINCT source, schemaName, session, adjustmentBasis FROM hourlyBars"
    ).fetchall()
    for provider, schemaName, session, adjustmentBasis in identities:
        BarIdentity(str(provider), str(schemaName), str(session), str(adjustmentBasis))


def saveBarsToDuckdb(
    frame: pd.DataFrame,
    dbPath: str,
    identity: BarIdentity,
) -> dict[str, int]:
    if not isinstance(identity, BarIdentity):
        raise TypeError("identity must be a validated BarIdentity")
    if frame.empty:
        return {"rowsBefore": 0, "incomingRows": 0, "newKeyCount": 0, "rowsAfter": 0}

    import duckdb
    import pandas as pd

    missingColumns = [column for column in BAR_COLUMNS if column not in frame.columns]
    if missingColumns:
        raise ValueError(f"Market bars are missing required columns: {missingColumns}")
    incoming = frame[list(BAR_COLUMNS)].copy()
    incoming["symbol"] = incoming["symbol"].astype(str)
    if incoming["symbol"].str.len().eq(0).any():
        raise ValueError("Market bars must have a non-empty symbol")
    incoming["ts"] = pd.to_datetime(incoming["ts"], utc=True, errors="raise")
    if incoming.duplicated(subset=["symbol", "ts"]).any():
        raise ValueError("Incoming market bars contain duplicate symbol/timestamp keys")

    incoming["source"] = identity.provider
    incoming["schemaName"] = identity.schemaName
    incoming["session"] = identity.session
    incoming["adjustmentBasis"] = identity.adjustmentBasis
    incoming["ingestedAt"] = pd.Timestamp.now(tz="UTC")

    databasePath = Path(dbPath)
    databasePath.parent.mkdir(parents=True, exist_ok=True)
    connection = duckdb.connect(str(databasePath))
    try:
        ensureHourlyBarsTable(connection)
        connection.register("incomingBars", incoming)
        connection.execute("BEGIN TRANSACTION")
        try:
            rowsBefore = int(connection.execute("SELECT COUNT(*) FROM hourlyBars").fetchone()[0])
            incomingRows = int(connection.execute("SELECT COUNT(*) FROM incomingBars").fetchone()[0])
            newKeyCount = int(
                connection.execute(
                    """
                    SELECT COUNT(*) FROM incomingBars i
                    WHERE NOT EXISTS (
                        SELECT 1 FROM hourlyBars h
                        WHERE h.symbol = i.symbol
                          AND h.ts = i.ts
                          AND h.source = i.source
                          AND h.schemaName = i.schemaName
                          AND h.session = i.session
                          AND h.adjustmentBasis = i.adjustmentBasis
                    )
                    """
                ).fetchone()[0]
            )
            connection.execute(
                """
                INSERT INTO hourlyBars (
                    symbol, ts, open, high, low, close, volume, source,
                    schemaName, session, adjustmentBasis, ingestedAt
                )
                SELECT
                    symbol, ts, open, high, low, close, volume, source,
                    schemaName, session, adjustmentBasis, ingestedAt
                FROM incomingBars
                ON CONFLICT(symbol, ts, source, schemaName, session, adjustmentBasis)
                DO UPDATE SET
                    open = excluded.open,
                    high = excluded.high,
                    low = excluded.low,
                    close = excluded.close,
                    volume = excluded.volume,
                    ingestedAt = excluded.ingestedAt
                """
            )
            rowsAfter = int(connection.execute("SELECT COUNT(*) FROM hourlyBars").fetchone()[0])
            connection.execute("COMMIT")
        except Exception:
            try:
                connection.execute("ROLLBACK")
            except duckdb.Error:
                pass
            raise
    finally:
        connection.close()

    expectedAfter = rowsBefore + newKeyCount
    if rowsAfter != expectedAfter:
        raise RuntimeError(
            "DuckDB invariant violated after upsert: "
            f"rowsBefore={rowsBefore}, newKeys={newKeyCount}, "
            f"expectedAfter={expectedAfter}, actualAfter={rowsAfter}."
        )
    return {
        "rowsBefore": rowsBefore,
        "incomingRows": incomingRows,
        "newKeyCount": newKeyCount,
        "rowsAfter": rowsAfter,
    }
