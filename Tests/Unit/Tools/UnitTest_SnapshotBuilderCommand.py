from __future__ import annotations

import importlib.util
import os
import subprocess
import tempfile
import unittest
from pathlib import Path

HAS_DATAFETCHER_DEPENDENCIES = all(
    importlib.util.find_spec(name) for name in ("duckdb", "pandas")
)
if (
    os.environ.get("BTE_REQUIRE_DATAFETCHER_TEST_DEPENDENCIES") == "1"
    and not HAS_DATAFETCHER_DEPENDENCIES
):
    raise RuntimeError(
        "DataFetcher test dependencies are required; install DataFetcher/requirements.txt"
    )


class SnapshotBuilderCommandTest(unittest.TestCase):
    def setUp(self) -> None:
        executable = os.environ.get("BTE_SNAPSHOT_BUILDER", "")
        self.assertTrue(executable, "BTE_SNAPSHOT_BUILDER must name the built target")
        self.executable = Path(executable)
        self.assertTrue(self.executable.is_file())

    def write_symbol(self, directory: Path, rows: str) -> None:
        directory.mkdir(parents=True)
        (directory / "SYN.csv").write_text(
            "symbol,ts,open,high,low,close,volume,schemaName\n" + rows,
            encoding="utf-8",
        )

    def write_identity_symbol(
        self, directory: Path, provider: str, session: str, adjustment_basis: str
    ) -> None:
        directory.mkdir(parents=True)
        (directory / "SYN.csv").write_text(
            "symbol,ts,open,high,low,close,volume,source,schemaName,session,adjustmentBasis\n"
            "SYN,2024-01-02 14:30:00+00:00,100,102,99,101,1200,"
            f"{provider},ohlcv-1h,{session},{adjustment_basis}\n"
            "SYN,2024-01-02 15:30:00+00:00,101,103,100,102,2300,"
            f"{provider},ohlcv-1h,{session},{adjustment_basis}\n",
            encoding="utf-8",
        )

    def run_builder(
        self, source: Path, store: Path, profile: str | None = None
    ) -> subprocess.CompletedProcess[str]:
        command = [str(self.executable)]
        if profile is not None:
            command.extend(["--profile", profile])
        command.extend([str(source), str(store), "a" * 64, "b" * 64, "SYN"])
        return subprocess.run(
            command,
            check=False,
            capture_output=True,
            text=True,
            timeout=30,
        )

    @unittest.skipUnless(
        HAS_DATAFETCHER_DEPENDENCIES, "DataFetcher dependencies are not installed"
    )
    def test_multiple_yahoo_fetch_observations_reach_snapshot(self) -> None:
        import sys
        from unittest.mock import Mock, patch

        import pandas as pd

        sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "DataFetcher"))
        import FetchYahoo
        import GetFromDb
        from MarketDataStore import YAHOO_IDENTITY

        ticker = Mock()
        ticker.history.return_value = pd.DataFrame(
            {
                "Open": [100.0],
                "High": [102.0],
                "Low": [99.0],
                "Close": [101.0],
                "Volume": [1000.0],
                "Stock Splits": [0.0],
            },
            index=pd.to_datetime(["2024-06-07T19:30:00Z"]),
        )
        ticker.get_splits.return_value = pd.Series(
            [2.0, 2.0, 2.0, 3.0, 4.0, 10.0],
            index=pd.to_datetime(
                [
                    "2000-06-27T13:30:00Z",
                    "2001-09-17T13:30:00Z",
                    "2006-04-07T13:30:00Z",
                    "2007-09-11T13:30:00Z",
                    "2021-07-20T13:30:00Z",
                    "2024-06-10T13:30:00Z",
                ]
            ),
        )
        with tempfile.TemporaryDirectory(prefix="bte-split-pipeline-") as temporary:
            root = Path(temporary)
            db = str(root / "store.duckdb")
            with patch.object(FetchYahoo.yf, "Ticker", return_value=ticker):
                for end in ("2024-06-08", "2024-06-09", "2024-06-10"):
                    FetchYahoo.fetchAndStoreSymbols(["SYN"], "2024-06-07", end, db)
            source = root / "Source"
            source.mkdir()
            GetFromDb.exportDuckdbToCsv(
                db,
                str(source / "SYN.csv"),
                symbol="SYN",
                identity=YAHOO_IDENTITY,
                includeProvenance=True,
            )
            observation = pd.read_csv(source / "SYN.csv").loc[0, "splitEventInfo"]
            parts = observation.split(" / ")
            self.assertEqual(len(parts), 3)
            self.assertGreater(len(observation), 1024)
            built = self.run_builder(source, root / "Store", "yahooRegularSession")
            self.assertEqual(built.returncode, 0, built.stderr)
            manifest = (
                root
                / "Store"
                / "Snapshots"
                / built.stdout.strip()
                / "Manifest.btesnapshot"
            ).read_text()
            for part in parts:
                self.assertIn(part, manifest)
                self.assertIn(part, built.stderr)

    def test_one_row_build_is_deterministic_and_published_outside_source(self) -> None:
        with tempfile.TemporaryDirectory(prefix="bte-snapshot-command-") as temporary:
            root = Path(temporary)
            source = root / "Source"
            store = root / "Store"
            self.write_symbol(
                source,
                "SYN,2024-01-01 23:00:00+00:00,100,102,99,101,1200,ohlcv-1h\n",
            )

            first = self.run_builder(source, store)
            second = self.run_builder(source, store)

            self.assertEqual(first.returncode, 0, first.stderr)
            self.assertEqual(second.returncode, 0, second.stderr)
            snapshot_id = first.stdout.strip()
            self.assertEqual(snapshot_id, second.stdout.strip())
            self.assertRegex(snapshot_id, r"^[0-9a-f]{64}$")
            self.assertTrue(
                (store / "Snapshots" / snapshot_id / "Manifest.btesnapshot").is_file()
            )
            self.assertFalse((source / "Snapshots").exists())

    def test_invalid_arguments_and_out_of_order_rows_fail_without_snapshot(
        self,
    ) -> None:
        invalid = subprocess.run(
            [str(self.executable)], check=False, capture_output=True, text=True,
            timeout=30,
        )
        self.assertEqual(invalid.returncode, 2)
        self.assertIn("Usage:", invalid.stderr)

        with tempfile.TemporaryDirectory(prefix="bte-snapshot-command-") as temporary:
            root = Path(temporary)
            source = root / "Source"
            store = root / "Store"
            self.write_symbol(
                source,
                "SYN,2024-01-02 00:00:00+00:00,101,103,100,102,100,ohlcv-1h\n"
                "SYN,2024-01-01 23:00:00+00:00,100,102,99,101,100,ohlcv-1h\n",
            )

            rejected = self.run_builder(source, store)

            self.assertEqual(rejected.returncode, 1)
            self.assertIn("increasing", rejected.stderr)
            self.assertFalse((store / "Snapshots").exists())

    def test_yahoo_regular_session_requires_explicit_profile(self) -> None:
        with tempfile.TemporaryDirectory(prefix="bte-snapshot-command-") as temporary:
            root = Path(temporary)
            source = root / "Source"
            store = root / "Store"
            self.write_identity_symbol(source, "yahoo", "regular", "unknown")

            default_profile = self.run_builder(source, store)

            self.assertEqual(default_profile.returncode, 1)
            self.assertIn("Yahoo regular-session", default_profile.stderr)
            self.assertFalse((store / "Snapshots").exists())

            yahoo_profile = self.run_builder(
                source, store, profile="yahooRegularSession"
            )

            self.assertEqual(yahoo_profile.returncode, 0, yahoo_profile.stderr)
            self.assertIn("Yahoo research only", yahoo_profile.stderr)
            self.assertIn(
                "split events best-effort or unavailable", yahoo_profile.stderr
            )
            self.assertIn("unknown/unverified", yahoo_profile.stderr)
            manifest = (
                store
                / "Snapshots"
                / yahoo_profile.stdout.strip()
                / "Manifest.btesnapshot"
            ).read_text(encoding="utf-8")
            self.assertIn("profile=yahooRegularSession\n", manifest)
            self.assertIn("adjustmentBasis=unknown", manifest)
            self.assertIn("generally already split-adjusted", manifest)
            self.assertIn("exceptions are possible", manifest)
            self.assertIn("volume basis unverified", manifest)
            self.assertIn("no automatic split adjustment", manifest)

    def test_split_observation_states_are_visible_and_hash_bound(self) -> None:
        for state in (
            "known-unverified;event=2024-01-02T15:30:00Z;ratio=10",
            "failed",
            "unavailable",
            "empty-unverified",
        ):
            with (
                self.subTest(state=state),
                tempfile.TemporaryDirectory(prefix="bte-split-command-") as temporary,
            ):
                root = Path(temporary)
                source = root / "Source"
                store = root / "Store"
                self.write_identity_symbol(source, "yahoo", "regular", "unknown")
                csv = source / "SYN.csv"
                lines = csv.read_text().splitlines()
                observation = "state=" + state + ";coverage=unverified"
                csv.write_text(
                    lines[0]
                    + ",splitEventInfo\n"
                    + "\n".join(line + "," + observation for line in lines[1:])
                    + "\n"
                )
                built = self.run_builder(source, store, profile="yahooRegularSession")
                self.assertEqual(built.returncode, 0, built.stderr)
                self.assertIn(observation, built.stderr)
                self.assertIn("no automatic split adjustment", built.stderr)
                manifest = (
                    store / "Snapshots" / built.stdout.strip() / "Manifest.btesnapshot"
                ).read_text()
                self.assertIn("splitObservation=SYN;" + observation, manifest)
                self.assertNotIn("coverage=complete", manifest)

    def test_default_profile_preserves_databento_all_session_builds(self) -> None:
        with tempfile.TemporaryDirectory(prefix="bte-snapshot-command-") as temporary:
            root = Path(temporary)
            source = root / "Source"
            store = root / "Store"
            self.write_identity_symbol(source, "databento", "all", "raw")

            built = self.run_builder(source, store)

            self.assertEqual(built.returncode, 0, built.stderr)
            manifest = (
                store / "Snapshots" / built.stdout.strip() / "Manifest.btesnapshot"
            ).read_text(encoding="utf-8")
            self.assertIn("profile=vendorExtendedHours\n", manifest)

    def test_yahoo_profile_rejects_mismatched_or_missing_identity(self) -> None:
        identities = (
            ("databento", "all", "raw"),
            ("yahoo", "all", "raw"),
            ("yahoo", "regular", "splitAdjusted"),
            ("yahoo", "regular", "raw"),
        )
        with tempfile.TemporaryDirectory(prefix="bte-snapshot-command-") as temporary:
            root = Path(temporary)
            for index, identity in enumerate(identities):
                with self.subTest(identity=identity):
                    source = root / f"Source-{index}"
                    store = root / f"Store-{index}"
                    self.write_identity_symbol(source, *identity)

                    rejected = self.run_builder(
                        source, store, profile="yahooRegularSession"
                    )

                    self.assertEqual(rejected.returncode, 1)
                    self.assertFalse((store / "Snapshots").exists())

            source = root / "Source-no-identity"
            store = root / "Store-no-identity"
            self.write_symbol(
                source,
                "SYN,2024-01-02 14:30:00+00:00,100,102,99,101,1200,ohlcv-1h\n",
            )

            rejected = self.run_builder(source, store, profile="yahooRegularSession")

            self.assertEqual(rejected.returncode, 1)
            self.assertFalse((store / "Snapshots").exists())

    def test_profile_option_without_value_or_required_arguments_reports_usage(self) -> None:
        for args in (["--profile"], ["--profile", "yahooRegularSession"]):
            with self.subTest(args=args):
                result = subprocess.run(
                    [str(self.executable), *args],
                    check=False,
                    capture_output=True,
                    text=True,
                )
                self.assertEqual(result.returncode, 2)
                self.assertIn("Usage:", result.stderr)
                self.assertEqual(result.stdout, "")

    def test_unknown_snapshot_profile_is_rejected(self) -> None:
        with tempfile.TemporaryDirectory(prefix="bte-snapshot-command-") as temporary:
            root = Path(temporary)
            source = root / "Source"
            store = root / "Store"
            self.write_symbol(
                source,
                "SYN,2024-01-02 14:30:00+00:00,100,102,99,101,1200,ohlcv-1h\n",
            )

            rejected = self.run_builder(source, store, profile="unknown")

            self.assertEqual(rejected.returncode, 2)
            self.assertFalse((store / "Snapshots").exists())

    def test_unknown_option_is_rejected_without_writing(self) -> None:
        with tempfile.TemporaryDirectory(prefix="bte-snapshot-command-") as temporary:
            root = Path(temporary)
            store = root / "Store"
            result = subprocess.run(
                [str(self.executable), "--unknown", "value", str(root / "Source"),
                 str(store), "a" * 64, "b" * 64, "SYN"],
                capture_output=True, text=True,
            )
            self.assertEqual(result.returncode, 2)
            self.assertIn("Usage:", result.stderr)
            self.assertFalse(store.exists())


if __name__ == "__main__":
    unittest.main()
