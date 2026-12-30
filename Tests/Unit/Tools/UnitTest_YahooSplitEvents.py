from __future__ import annotations

import importlib.util
import os
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import Mock, patch

HAS_DEPENDENCIES = all(importlib.util.find_spec(name) for name in ("pandas", "yfinance"))
REQUIRE_DEPENDENCIES = os.environ.get("BTE_REQUIRE_DATAFETCHER_TEST_DEPENDENCIES") == "1"
if REQUIRE_DEPENDENCIES and not HAS_DEPENDENCIES:
    raise RuntimeError(
        "DataFetcher test dependencies are required; install DataFetcher/requirements.txt"
    )
if HAS_DEPENDENCIES:
    import pandas as pd

    sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "DataFetcher"))
    import FetchYahoo
    import GetFromDb
    from MarketDataStore import YAHOO_IDENTITY


@unittest.skipUnless(HAS_DEPENDENCIES, "DataFetcher dependencies are not installed")
class YahooSplitEventsTest(unittest.TestCase):
    def raw(self):
        return pd.DataFrame(
            {
                "Open": [100.0, 10.0],
                "High": [102.0, 11.0],
                "Low": [99.0, 9.0],
                "Close": [101.0, 10.0],
                "Volume": [100.0, 1000.0],
                "Stock Splits": [0.0, 10.0],
            },
            index=pd.to_datetime(["2024-06-07T19:30:00Z", "2024-06-10T13:30:00Z"]),
        )

    def test_known_events_survive_fetch_store_export_and_failed_refetch(self):
        ticker = Mock()
        ticker.history.return_value = self.raw()
        ticker.get_splits.return_value = pd.Series(
            [10.0], index=pd.to_datetime(["2024-06-10T13:30:00Z"])
        )
        with (
            tempfile.TemporaryDirectory() as temporary,
            patch.object(FetchYahoo.yf, "Ticker", return_value=ticker),
        ):
            root = Path(temporary)
            db = str(root / "store.duckdb")
            # End event is outside half-open bar selection but remains informational.
            FetchYahoo.fetchAndStoreSymbols(
                ["NVDA"], "2024-06-07T19:30:00Z", "2024-06-10T13:30:00Z", db
            )
            ticker.history.return_value = self.raw().drop(columns=["Stock Splits"])
            ticker.get_splits.side_effect = RuntimeError("offline")
            FetchYahoo.fetchAndStoreSymbols(
                ["NVDA"], "2024-06-07T19:30:00Z", "2024-06-10T13:30:00Z", db
            )
            output = root / "NVDA.csv"
            count, _ = GetFromDb.exportDuckdbToCsv(
                db,
                str(output),
                symbol="NVDA",
                identity=YAHOO_IDENTITY,
                includeProvenance=True,
            )
            exported = pd.read_csv(output)
            self.assertEqual(count, 1)
            self.assertEqual(exported.loc[0, "open"], 100)
            self.assertEqual(exported.loc[0, "volume"], 100)
            info = exported.loc[0, "splitEventInfo"]
            self.assertIn("state=known-unverified", info)
            self.assertIn("queryState=failed", info)
            self.assertIn("event=2024-06-10T13:30:00+00:00;ratio=10", info)
            self.assertIn("coverage=unverified", info)
            self.assertNotIn("coverage=complete", info)

    def test_empty_unavailable_failed_and_known_history_are_distinct(self):
        for response, state in (
            (None, "unavailable"),
            (pd.Series(dtype=float), "empty-unverified"),
            (RuntimeError("offline"), "failed"),
        ):
            with self.subTest(state=state):
                ticker = Mock()
                ticker.history.return_value = self.raw().drop(columns=["Stock Splits"])
                if isinstance(response, Exception):
                    ticker.get_splits.side_effect = response
                else:
                    ticker.get_splits.return_value = response
                with patch.object(FetchYahoo.yf, "Ticker", return_value=ticker):
                    frame = FetchYahoo.fetchYahooSymbol(
                        "NVDA", "2024-06-07", "2024-06-11"
                    )
                self.assertIn("state=" + state + ";", frame.attrs["splitEventInfo"])
                self.assertIn("coverage=unverified", frame.attrs["splitEventInfo"])
                self.assertEqual(frame["close"].tolist(), [101, 10])
                ticker.history.return_value = self.raw()
                with patch.object(FetchYahoo.yf, "Ticker", return_value=ticker):
                    known = FetchYahoo.fetchYahooSymbol(
                        "NVDA", "2024-06-07", "2024-06-11"
                    )
                self.assertIn("state=known-unverified", known.attrs["splitEventInfo"])
                self.assertIn("ratio=10", known.attrs["splitEventInfo"])


if __name__ == "__main__":
    unittest.main()
