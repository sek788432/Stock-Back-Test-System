from __future__ import annotations

import importlib.util
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import Mock, patch

HAS_DEPENDENCIES = all(importlib.util.find_spec(name) for name in ("duckdb", "pandas", "yfinance"))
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
    import FetchYahoo  # noqa: E402
    from MarketDataStore import YAHOO_IDENTITY, saveBarsToDuckdb  # noqa: E402

    FETCHER_PATH = REPOSITORY_ROOT / "DataFetcher" / "FetchYahoo.py"


@unittest.skipUnless(HAS_DEPENDENCIES, "DataFetcher dependencies are not installed")
class FetchYahooCliTest(unittest.TestCase):
    def test_help_exposes_explicit_historical_window_and_store_path(self) -> None:
        result = subprocess.run(
            [sys.executable, str(FETCHER_PATH), "--help"],
            capture_output=True,
            check=False,
            text=True,
        )

        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("--start-ts", result.stdout)
        self.assertIn("--end-ts", result.stdout)
        self.assertIn("--db-path", result.stdout)

    def test_normalization_preserves_utc_half_hour_labels_and_provider_close(self) -> None:
        timestamps = pd.DatetimeIndex(
            ["2026-11-19 09:30:00", "2026-11-19 10:30:00"],
            tz="America/New_York",
        )
        raw = pd.DataFrame(
            {
                "Open": [100.0, 101.0],
                "High": [102.0, 103.0],
                "Low": [99.0, 100.0],
                "Close": [101.0, 102.0],
                "Adj Close": [90.0, 91.0],
                "Volume": [1000.0, 1200.0],
            },
            index=timestamps,
        )

        normalized = FetchYahoo.normalizeYahooFrame(
            raw,
            "AAPL",
            "2026-11-19T00:00:00Z",
            "2026-11-20T00:00:00Z",
        )

        self.assertEqual(
            normalized["ts"].tolist(),
            [
                pd.Timestamp("2026-11-19T14:30:00Z"),
                pd.Timestamp("2026-11-19T15:30:00Z"),
            ],
        )
        self.assertEqual(normalized["close"].tolist(), [101.0, 102.0])
        self.assertEqual(normalized["symbol"].tolist(), ["AAPL", "AAPL"])

    def test_normalization_quantizes_to_snapshot_price_and_volume_scale(self) -> None:
        raw = pd.DataFrame(
            {
                "Open": [100.1234567896],
                "High": [102.0000000004],
                "Low": [99.9999999996],
                "Close": [101.0000000004],
                "Volume": [1200.1234567],
            },
            index=pd.DatetimeIndex(
                ["2026-11-19 09:30:00"], tz="America/New_York"
            ),
        )

        normalized = FetchYahoo.normalizeYahooFrame(
            raw,
            "AAPL",
            "2026-11-19T00:00:00Z",
            "2026-11-20T00:00:00Z",
        )

        self.assertEqual(normalized.loc[0, "open"], 100.12345679)
        self.assertEqual(normalized.loc[0, "high"], 102.0)
        self.assertEqual(normalized.loc[0, "low"], 100.0)
        self.assertEqual(normalized.loc[0, "close"], 101.0)
        self.assertEqual(normalized.loc[0, "volume"], 1200.123457)

    def test_normalization_rejects_naive_timestamp_index(self) -> None:
        raw = pd.DataFrame(
            {
                "Open": [100.0],
                "High": [102.0],
                "Low": [99.0],
                "Close": [101.0],
                "Volume": [1000.0],
            },
            index=pd.DatetimeIndex(["2026-11-19 09:30:00"]),
        )

        with self.assertRaisesRegex(ValueError, "timezone-aware"):
            FetchYahoo.normalizeYahooFrame(
                raw,
                "AAPL",
                "2026-11-19T00:00:00Z",
                "2026-11-20T00:00:00Z",
            )

    def test_normalization_rejects_out_of_session_and_invalid_ohlc(self) -> None:
        extended = pd.DataFrame(
            {"Open": [100.0], "High": [102.0], "Low": [99.0], "Close": [101.0], "Volume": [10.0]},
            index=pd.DatetimeIndex(["2026-11-19 08:30:00"], tz="America/New_York"),
        )
        with self.assertRaisesRegex(ValueError, "regular session"):
            FetchYahoo.normalizeYahooFrame(
                extended,
                "AAPL",
                "2026-11-19T00:00:00Z",
                "2026-11-20T00:00:00Z",
            )

        invalid = pd.DataFrame(
            {"Open": [100.0], "High": [99.0], "Low": [99.0], "Close": [101.0], "Volume": [10.0]},
            index=pd.DatetimeIndex(["2026-11-19 09:30:00"], tz="America/New_York"),
        )
        with self.assertRaisesRegex(ValueError, "OHLC"):
            FetchYahoo.normalizeYahooFrame(
                invalid,
                "AAPL",
                "2026-11-19T00:00:00Z",
                "2026-11-20T00:00:00Z",
            )


    def test_normalization_uses_an_exclusive_end_boundary(self) -> None:
        timestamps = pd.DatetimeIndex(
            ["2026-11-19 09:30:00", "2026-11-19 10:30:00"],
            tz="America/New_York",
        )
        raw = pd.DataFrame(
            {
                "Open": [100.0, 101.0],
                "High": [102.0, 103.0],
                "Low": [99.0, 100.0],
                "Close": [101.0, 102.0],
                "Volume": [1000.0, 1200.0],
            },
            index=timestamps,
        )

        normalized = FetchYahoo.normalizeYahooFrame(
            raw,
            "AAPL",
            "2026-11-19T00:00:00Z",
            "2026-11-19T15:30:00Z",
        )

        self.assertEqual(
            normalized["ts"].tolist(),
            [pd.Timestamp("2026-11-19T14:30:00Z")],
        )

    def test_normalization_rejects_duplicate_bar_labels(self) -> None:
        timestamps = pd.DatetimeIndex(
            ["2026-11-19 09:30:00", "2026-11-19 09:30:00"],
            tz="America/New_York",
        )
        raw = pd.DataFrame(
            {
                "Open": [100.0, 100.0],
                "High": [102.0, 102.0],
                "Low": [99.0, 99.0],
                "Close": [101.0, 101.0],
                "Volume": [1000.0, 1000.0],
            },
            index=timestamps,
        )

        with self.assertRaisesRegex(ValueError, "duplicate timestamps"):
            FetchYahoo.normalizeYahooFrame(
                raw,
                "AAPL",
                "2026-11-19T00:00:00Z",
                "2026-11-20T00:00:00Z",
            )

    def test_fetch_requests_hourly_history_without_client_adjustments(self) -> None:
        timestamps = pd.DatetimeIndex(
            ["2026-11-19 09:30:00"],
            tz="America/New_York",
        )
        ticker = Mock()
        ticker.history.return_value = pd.DataFrame(
            {"Open": [100.0], "High": [102.0], "Low": [99.0], "Close": [101.0], "Volume": [1000.0]},
            index=timestamps,
        )

        with patch.object(FetchYahoo.yf, "Ticker", return_value=ticker):
            result = FetchYahoo.fetchYahooSymbol(
                "AAPL",
                "2026-11-19T00:00:00Z",
                "2026-11-20T00:00:00Z",
            )

        options = ticker.history.call_args.kwargs
        self.assertEqual(result.loc[0, "close"], 101.0)
        self.assertEqual(options["interval"], "1h")
        self.assertFalse(options["prepost"])
        self.assertFalse(options["auto_adjust"])
        self.assertFalse(options["back_adjust"])
        self.assertFalse(options["repair"])
        self.assertTrue(options["actions"])
        self.assertFalse(options["rounding"])
        self.assertEqual(
            options["start"], pd.Timestamp("2026-11-19T00:00:00Z").to_pydatetime()
        )
        self.assertEqual(
            options["end"], pd.Timestamp("2026-11-20T00:00:00Z").to_pydatetime()
        )
        self.assertFalse(FetchYahoo.yf.config.debug.hide_exceptions)


    def test_empty_history_leaves_database_unchanged(self) -> None:
        with tempfile.TemporaryDirectory(prefix="bte-yahoo-fetcher-") as directory:
            ticker = Mock()
            ticker.history.return_value = pd.DataFrame()
            database = Path(directory) / "no-data.duckdb"
            with patch.object(FetchYahoo.yf, "Ticker", return_value=ticker):
                result = FetchYahoo.fetchAndStoreSymbols(
                    ["AAPL"],
                    "2026-11-19T00:00:00Z",
                    "2026-11-20T00:00:00Z",
                    str(database),
                )

            self.assertEqual(result, (0, ["AAPL"]))
            self.assertFalse(database.exists())

    def test_all_empty_cli_fetch_exits_nonzero_without_mutating_database(self) -> None:
        with tempfile.TemporaryDirectory(prefix="bte-yahoo-empty-cli-") as directory:
            root = Path(directory)
            symbolFile = root / "Symbols.txt"
            symbolFile.write_text("AAPL\nMSFT\n", encoding="utf-8")
            database = root / "empty.duckdb"
            existingBars = pd.DataFrame(
                {
                    "symbol": ["AAPL"],
                    "ts": [pd.Timestamp("2026-11-18T14:30:00Z")],
                    "open": [100.0],
                    "high": [102.0],
                    "low": [99.0],
                    "close": [101.0],
                    "volume": [1000.0],
                }
            )
            saveBarsToDuckdb(existingBars, str(database), YAHOO_IDENTITY)
            connection = duckdb.connect(str(database), read_only=True)
            originalRows = connection.execute(
                "SELECT * FROM hourlyBars ORDER BY symbol, ts"
            ).fetchall()
            connection.close()
            ticker = Mock()
            ticker.history.return_value = pd.DataFrame()
            arguments = [
                "--symbol-file",
                str(symbolFile),
                "--db-path",
                str(database),
                "--start-ts",
                "2026-11-19T00:00:00Z",
                "--end-ts",
                "2026-11-20T00:00:00Z",
            ]

            with patch.object(FetchYahoo.yf, "Ticker", return_value=ticker):
                with self.assertRaises(SystemExit) as error:
                    FetchYahoo.main(arguments)

            self.assertEqual(error.exception.code, 2)
            self.assertTrue(database.exists())
            connection = duckdb.connect(str(database), read_only=True)
            currentRows = connection.execute(
                "SELECT * FROM hourlyBars ORDER BY symbol, ts"
            ).fetchall()
            connection.close()
            self.assertEqual(currentRows, originalRows)

    def test_request_failure_propagates_without_creating_database(self) -> None:
        with tempfile.TemporaryDirectory(prefix="bte-yahoo-fetcher-") as directory:
            database = Path(directory) / "request-failed.duckdb"
            ticker = Mock()
            ticker.history.side_effect = RuntimeError("Yahoo request failed")
            with patch.object(FetchYahoo.yf, "Ticker", return_value=ticker):
                with self.assertRaisesRegex(RuntimeError, "Yahoo request failed"):
                    FetchYahoo.fetchAndStoreSymbols(
                        ["AAPL"],
                        "2026-11-19T00:00:00Z",
                        "2026-11-20T00:00:00Z",
                        str(database),
                    )

            self.assertFalse(database.exists())


if __name__ == "__main__":
    unittest.main()
