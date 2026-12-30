from __future__ import annotations

import importlib.util
import os
from pathlib import Path
import sys
import tempfile
import unittest

HAS_DEPENDENCIES = all(importlib.util.find_spec(name) for name in ("duckdb", "pandas"))
REQUIRE_DEPENDENCIES = os.environ.get("BTE_REQUIRE_DATAFETCHER_TEST_DEPENDENCIES") == "1"
if REQUIRE_DEPENDENCIES and not HAS_DEPENDENCIES:
    raise RuntimeError(
        "DataFetcher test dependencies are required; install DataFetcher/requirements.txt"
    )
if HAS_DEPENDENCIES:
    import duckdb
    import pandas as pd

    REPOSITORY_ROOT = Path(__file__).resolve().parents[3]
    DATA_FETCHER_ROOT = REPOSITORY_ROOT / "DataFetcher"
    sys.path.insert(0, str(DATA_FETCHER_ROOT))

    from MarketDataStore import (  # noqa: E402
        BarIdentity,
        YAHOO_IDENTITY,
        saveBarsToDuckdb,
    )


@unittest.skipUnless(HAS_DEPENDENCIES, "DataFetcher dependencies are not installed")
class MarketDataStoreTest(unittest.TestCase):
    def setUp(self) -> None:
        self.temporary = tempfile.TemporaryDirectory(prefix="bte-market-data-store-")
        self.root = Path(self.temporary.name)

    def tearDown(self) -> None:
        self.temporary.cleanup()

    @staticmethod
    def barFrame(symbol: str = "AAPL") -> pd.DataFrame:
        return pd.DataFrame(
            {
                "symbol": [symbol],
                "ts": [pd.Timestamp("2026-11-19T14:30:00Z")],
                "open": [100.0],
                "high": [102.0],
                "low": [99.0],
                "close": [101.0],
                "volume": [1000.0],
            }
        )

    def test_yahoo_identity_does_not_claim_raw_split_adjustment(self) -> None:
        self.assertEqual(
            YAHOO_IDENTITY,
            BarIdentity("yahoo", "ohlcv-1h", "regular", "unknown"),
        )
        self.assertEqual(BarIdentity("yahoo", "ohlcv-1h", "all", "unknown").session, "all")
        with self.assertRaisesRegex(ValueError, "Yahoo identity"):
            BarIdentity("yahoo", "ohlcv-1h", "extended", "unknown")
        with self.assertRaisesRegex(ValueError, "adjustment basis"):
            BarIdentity("yahoo", "ohlcv-1h", "regular", "raw")
        with self.assertRaisesRegex(ValueError, "Unsupported provider"):
            BarIdentity("unknown", "ohlcv-1h", "regular", "raw")

    def test_upsert_is_idempotent_for_the_same_provider_and_bar_key(self) -> None:
        database = self.root / "bars.duckdb"

        first = saveBarsToDuckdb(self.barFrame(), str(database), YAHOO_IDENTITY)
        second = saveBarsToDuckdb(self.barFrame(), str(database), YAHOO_IDENTITY)

        self.assertEqual(first["newKeyCount"], 1)
        self.assertEqual(second["newKeyCount"], 0)
        self.assertEqual(second["rowsAfter"], 1)
        connection = duckdb.connect(str(database), read_only=True)
        stored = connection.execute(
            "SELECT source, schemaName, session, adjustmentBasis FROM hourlyBars"
        ).fetchone()
        connection.close()
        self.assertEqual(stored, ("yahoo", "ohlcv-1h", "regular", "unknown"))

    def test_legacy_databento_rows_migrate_without_losing_values(self) -> None:
        database = self.root / "legacy.duckdb"
        connection = duckdb.connect(str(database))
        connection.execute(
            """
            CREATE TABLE hourlyBars (
                symbol TEXT NOT NULL,
                ts TIMESTAMPTZ NOT NULL,
                open DOUBLE NOT NULL,
                high DOUBLE NOT NULL,
                low DOUBLE NOT NULL,
                close DOUBLE NOT NULL,
                volume DOUBLE NOT NULL,
                source TEXT NOT NULL,
                schemaName TEXT NOT NULL,
                ingestedAt TIMESTAMPTZ NOT NULL,
                PRIMARY KEY(symbol, ts, source, schemaName)
            )
            """
        )
        connection.execute(
            """
            INSERT INTO hourlyBars VALUES (
                'MSFT', TIMESTAMPTZ '2026-11-19 14:30:00+00',
                100, 102, 99, 101, 1000, 'databento', 'ohlcv-1h',
                TIMESTAMPTZ '2026-11-19 15:00:00+00'
            )
            """
        )
        connection.close()

        saveBarsToDuckdb(self.barFrame(), str(database), YAHOO_IDENTITY)

        connection = duckdb.connect(str(database), read_only=True)
        rows = connection.execute(
            "SELECT symbol, source, session, adjustmentBasis FROM hourlyBars ORDER BY symbol"
        ).fetchall()
        connection.close()
        self.assertEqual(
            rows,
            [
                ("AAPL", "yahoo", "regular", "unknown"),
                ("MSFT", "databento", "all", "raw"),
            ],
        )

    def test_legacy_unknown_provider_is_rejected_without_migration(self) -> None:
        database = self.root / "unknown-source.duckdb"
        connection = duckdb.connect(str(database))
        connection.execute(
            """
            CREATE TABLE hourlyBars (
                symbol TEXT NOT NULL,
                ts TIMESTAMPTZ NOT NULL,
                open DOUBLE NOT NULL,
                high DOUBLE NOT NULL,
                low DOUBLE NOT NULL,
                close DOUBLE NOT NULL,
                volume DOUBLE NOT NULL,
                source TEXT NOT NULL,
                schemaName TEXT NOT NULL,
                ingestedAt TIMESTAMPTZ NOT NULL,
                PRIMARY KEY(symbol, ts, source, schemaName)
            )
            """
        )
        connection.execute(
            """
            INSERT INTO hourlyBars VALUES (
                'AAPL', TIMESTAMPTZ '2026-11-19 14:30:00+00',
                100, 102, 99, 101, 1000, 'other', 'ohlcv-1h',
                TIMESTAMPTZ '2026-11-19 15:00:00+00'
            )
            """
        )
        connection.close()

        with self.assertRaisesRegex(ValueError, "cannot infer provenance"):
            saveBarsToDuckdb(self.barFrame(), str(database), YAHOO_IDENTITY)

        connection = duckdb.connect(str(database), read_only=True)
        columns = [row[1] for row in connection.execute("PRAGMA table_info('hourlyBars')").fetchall()]
        connection.close()
        self.assertNotIn("session", columns)


if __name__ == "__main__":
    unittest.main()
