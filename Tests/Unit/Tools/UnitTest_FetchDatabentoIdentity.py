from __future__ import annotations

import importlib.util
import os
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

HAS_DEPENDENCIES = all(importlib.util.find_spec(name) for name in ("databento", "duckdb", "pandas"))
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

    import FetchDatabento  # noqa: E402
    from MarketDataStore import YAHOO_IDENTITY, saveBarsToDuckdb  # noqa: E402


@unittest.skipUnless(HAS_DEPENDENCIES, "DataFetcher dependencies are not installed")
class FetchDatabentoIdentityTest(unittest.TestCase):
    def setUp(self) -> None:
        self.temporary = tempfile.TemporaryDirectory(prefix="bte-databento-identity-")
        self.database = str(Path(self.temporary.name) / "bars.duckdb")
        self.frame = pd.DataFrame(
            {
                "symbol": ["AAPL"],
                "ts": [pd.Timestamp("2026-11-19T14:30:00Z")],
                "open": [100.0],
                "high": [102.0],
                "low": [99.0],
                "close": [101.0],
                "volume": [1000.0],
            }
        )

    def tearDown(self) -> None:
        self.temporary.cleanup()

    def test_databento_roundtrip_and_coverage_ignore_same_key_yahoo_rows(self) -> None:
        saveBarsToDuckdb(self.frame, self.database, YAHOO_IDENTITY)
        self.assertEqual(FetchDatabento.loadCoverageForRange(
            self.database, "ohlcv-1h", ["AAPL"],
            "2026-11-19T00:00:00Z", "2026-11-20T00:00:00Z"), {})
        stats = FetchDatabento.saveToDuckdb(
            self.frame, self.database, "ohlcv-1h",
            [("AAPL", "2026-11-19T00:00:00Z", "2026-11-20T00:00:00Z")],
        )

        self.assertEqual(stats["newKeyCount"], 1)
        self.assertEqual(stats["rowsAfter"], 2)
        FetchDatabento.roundtripCheck(self.frame, self.database, "ohlcv-1h")
        coverage = FetchDatabento.loadCoverageForRange(
            self.database,
            "ohlcv-1h",
            ["AAPL"],
            "2026-11-19T00:00:00Z",
            "2026-11-20T00:00:00Z",
        )

        self.assertEqual(coverage["AAPL"], [(
            pd.Timestamp("2026-11-19T00:00:00Z"),
            pd.Timestamp("2026-11-20T00:00:00Z"),
        )])
        connection = duckdb.connect(self.database, read_only=True)
        try:
            identities = connection.execute(
                "SELECT DISTINCT source, session, adjustmentBasis "
                "FROM hourlyBars ORDER BY source"
            ).fetchall()
        finally:
            connection.close()
        self.assertEqual(
            identities,
            [("databento", "all", "raw"), ("yahoo", "regular", "unknown")],
        )

    def test_failed_databento_roundtrip_preserves_yahoo_and_interval_state(self) -> None:
        saveBarsToDuckdb(self.frame, self.database, YAHOO_IDENTITY)
        with (
            patch.object(FetchDatabento, "roundtripCheck", side_effect=RuntimeError("injected")),
            self.assertRaisesRegex(RuntimeError, "injected"),
        ):
            FetchDatabento.saveToDuckdb(
                self.frame, self.database, "ohlcv-1h",
                [("AAPL", "2026-11-19T00:00:00Z", "2026-11-20T00:00:00Z")],
            )
        with duckdb.connect(self.database, read_only=True) as connection:
            self.assertEqual(connection.execute("SELECT source, close FROM hourlyBars").fetchall(),
                             [("yahoo", 101.0)])
        self.assertEqual(FetchDatabento.loadCoverageForRange(
            self.database, "ohlcv-1h", ["AAPL"],
            "2026-11-19T00:00:00Z", "2026-11-20T00:00:00Z"), {})


if __name__ == "__main__":
    unittest.main()
