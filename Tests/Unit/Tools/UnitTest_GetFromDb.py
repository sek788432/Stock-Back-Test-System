from __future__ import annotations

import argparse
import importlib.util
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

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

    import GetFromDb  # noqa: E402
    from MarketDataStore import BarIdentity, YAHOO_IDENTITY, saveBarsToDuckdb  # noqa: E402
    from SourceManifest import (  # noqa: E402
        SOURCE_MANIFEST_NAME,
        loadSourceManifest,
        sourceFileDeclaration,
        writeSourceManifest,
    )


@unittest.skipUnless(HAS_DEPENDENCIES, "DataFetcher dependencies are not installed")
class GetFromDbIdentityTest(unittest.TestCase):
    def setUp(self) -> None:
        self.temporary = tempfile.TemporaryDirectory(prefix="bte-export-identity-")
        self.root = Path(self.temporary.name)
        self.symbolFile = self.root / "Symbols.txt"
        self.symbolFile.write_text("AAPL\n", encoding="utf-8")

    def tearDown(self) -> None:
        self.temporary.cleanup()

    def test_cli_accepts_unknown_adjustment_basis_filter(self) -> None:
        with patch.object(
            sys, "argv", ["GetFromDb.py", "--adjustment-basis", "unknown"]
        ):
            arguments = GetFromDb.parseArgs()

        self.assertEqual(arguments.adjustment_basis, "unknown")

    @staticmethod
    def barFrame(symbol: str = "AAPL", close: float = 101.0) -> pd.DataFrame:
        return pd.DataFrame(
            {
                "symbol": [symbol],
                "ts": [pd.Timestamp("2026-11-19T14:30:00Z")],
                "open": [100.0],
                "high": [max(close, 102.0)],
                "low": [99.0],
                "close": [close],
                "volume": [1000.0],
            }
        )

    def runExport(
        self,
        database: Path,
        outputDirectory: Path,
        *,
        provider: str | None = None,
        includeProvenance: bool = True,
    ) -> None:
        arguments = argparse.Namespace(
            symbol_file=str(self.symbolFile),
            db_path=str(database),
            out_dir=str(outputDirectory),
            schema_name=None,
            provider=provider,
            session=None,
            adjustment_basis=None,
            include_provenance=includeProvenance,
        )
        with (
            patch.object(GetFromDb, "parseArgs", return_value=arguments),
            patch.object(GetFromDb, "loadSymbols", return_value=["AAPL"]),
        ):
            GetFromDb.main()

    def runExportCli(
        self,
        database: Path,
        outputDirectory: Path,
        symbols: list[str],
    ) -> subprocess.CompletedProcess[str]:
        self.symbolFile.write_text("\n".join(symbols) + "\n", encoding="utf-8")
        return subprocess.run(
            [
                sys.executable,
                str(DATA_FETCHER_ROOT / "GetFromDb.py"),
                "--symbol-file",
                str(self.symbolFile),
                "--db-path",
                str(database),
                "--out-dir",
                str(outputDirectory),
            ],
            capture_output=True,
            check=False,
            text=True,
        )

    def seedExistingAaplExport(
        self,
        outputDirectory: Path,
    ) -> tuple[Path, bytes, Path, bytes]:
        outputDirectory.mkdir(parents=True)
        csvPath = outputDirectory / "AAPL.csv"
        csvBytes = (
            b"symbol,ts,open,high,low,close,volume\n"
            b"AAPL,2026-11-19T14:30:00Z,100,102,99,101,1000\n"
        )
        csvPath.write_bytes(csvBytes)
        manifestPath = outputDirectory / SOURCE_MANIFEST_NAME
        writeSourceManifest(
            outputDirectory,
            [sourceFileDeclaration(csvPath, "ohlcv-1h")],
        )
        return csvPath, csvBytes, manifestPath, manifestPath.read_bytes()

    @unittest.skipUnless(os.name == "posix", "Atomic directory exchange requires POSIX")
    def test_retained_missing_or_stale_declaration_cannot_overwrite_aapl(self) -> None:
        for stale in (False, True):
            with self.subTest(stale=stale):
                output = self.root / f"retained-{stale}"
                csvPath, csvBytes, _manifestPath, _ = self.seedExistingAaplExport(
                    output
                )
                retained = output / "MSFT.csv"
                retained.write_bytes(csvBytes.replace(b"AAPL", b"MSFT"))
                if stale:
                    writeSourceManifest(
                        output,
                        [
                            sourceFileDeclaration(csvPath, "ohlcv-1h"),
                            sourceFileDeclaration(retained, "ohlcv-1h"),
                        ],
                    )
                    retained.write_bytes(retained.read_bytes() + b"\n")
                before = {path.name: path.read_bytes() for path in output.iterdir()}
                database = self.root / f"retained-{stale}.duckdb"
                saveBarsToDuckdb(
                    self.barFrame(close=102),
                    str(database),
                    BarIdentity("databento", "ohlcv-1h", "all", "raw"),
                )
                with self.assertRaisesRegex(
                    ValueError, "no prior timeframe|stale source declaration"
                ):
                    self.runExport(database, output)
                self.assertEqual(
                    {path.name: path.read_bytes() for path in output.iterdir()}, before
                )

    @unittest.skipUnless(os.name == "posix", "Atomic directory exchange requires POSIX")
    def test_stage_write_and_publish_failures_preserve_generation(self) -> None:
        database = self.createMixedDatabase()
        for failure in ("export", "manifest", "publish"):
            with self.subTest(failure=failure):
                output = self.root / failure
                self.runExport(database, output, provider="yahoo")
                before = {path.name: path.read_bytes() for path in output.iterdir()}
                saveBarsToDuckdb(
                    self.barFrame(close=102), str(database), YAHOO_IDENTITY
                )
                name = {
                    "export": "exportDuckdbToCsv",
                    "manifest": "writeSourceManifest",
                }.get(failure)
                context = (
                    patch.object(
                        GetFromDb, name, side_effect=OSError("injected staging failure")
                    )
                    if name
                    else patch.object(GetFromDb, "_publishGeneration", side_effect=OSError("injected publication failure"))
                )
                with context, self.assertRaisesRegex(OSError, "injected"):
                    self.runExport(database, output, provider="yahoo")
                self.assertEqual(
                    {path.name: path.read_bytes() for path in output.iterdir()}, before
                )

    @unittest.skipUnless(os.name == "posix", "Atomic directory exchange requires POSIX")
    def test_unsupported_atomic_exchange_preserves_yahoo_generation(self) -> None:
        database = self.createMixedDatabase()
        output = self.root / "unsupported-exchange"
        self.runExport(database, output, provider="yahoo")
        before = {path.name: path.read_bytes() for path in output.iterdir()}
        saveBarsToDuckdb(self.barFrame(close=102), str(database), YAHOO_IDENTITY)
        with (
            patch.object(GetFromDb.sys, "platform", "unsupported"),
            self.assertRaisesRegex(RuntimeError, "Atomic directory exchange is unavailable"),
        ):
            self.runExport(database, output, provider="yahoo")
        self.assertEqual(
            {path.name: path.read_bytes() for path in output.iterdir()}, before
        )

    @unittest.skipUnless(os.name == "posix", "Atomic directory exchange requires POSIX")
    def test_filename_collisions_fail_before_creating_or_changing_outputs(self) -> None:
        database = self.root / "collision.duckdb"
        for symbol in ("BRK.B", "BRK_B"):
            saveBarsToDuckdb(
                self.barFrame(symbol),
                str(database),
                BarIdentity("databento", "ohlcv-1h", "all", "raw"),
            )
        output = self.root / "collision"
        result = self.runExportCli(database, output, ["BRK.B", "BRK_B"])
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("filename collision", result.stderr)
        self.assertFalse(output.exists())
        self.assertEqual(self.runExportCli(database, output, ["BRK_B"]).returncode, 0)
        before = {path.name: path.read_bytes() for path in output.iterdir()}
        for symbols in (["BRK.B", "BRK_B"], ["BRK.B"], ["BRK_B", "BRK_B"]):
            result = self.runExportCli(database, output, symbols)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("filename collision", result.stderr)
            self.assertEqual(
                {path.name: path.read_bytes() for path in output.iterdir()}, before
            )

    @unittest.skipUnless(os.name == "posix", "Atomic directory exchange requires POSIX")
    def test_case_insensitive_alias_rejected_without_changes(self) -> None:
        database = self.root / "case.duckdb"
        for symbol in ("AAPL", "aapl"):
            saveBarsToDuckdb(self.barFrame(symbol), str(database),
                             BarIdentity("databento", "ohlcv-1h", "all", "raw"))
        output = self.root / "case"
        result = self.runExportCli(database, output, ["AAPL", "aapl"])
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("filename collision", result.stderr)
        self.assertFalse(output.exists())
        self.assertEqual(self.runExportCli(database, output, ["AAPL"]).returncode, 0)
        before = {path.name: path.read_bytes() for path in output.iterdir()}
        result = self.runExportCli(database, output, ["aapl"])
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("filename collision", result.stderr)
        self.assertEqual({path.name: path.read_bytes() for path in output.iterdir()}, before)

    def test_export_end_bound_remains_inclusive_for_compatibility(self) -> None:
        database = self.root / "end-bound.duckdb"
        saveBarsToDuckdb(self.barFrame(), str(database), YAHOO_IDENTITY)
        for end, expected in (
            ("2026-11-19T14:29:59Z", 0),
            ("2026-11-19T14:30:00Z", 1),
            ("2026-11-19T14:30:01Z", 1),
        ):
            count, _ = GetFromDb.exportDuckdbToCsv(
                str(database),
                str(self.root / (end.replace(":", "_") + ".csv")),
                symbol="AAPL",
                identity=YAHOO_IDENTITY,
                includeProvenance=True,
                endTs=end,
            )
            self.assertEqual(count, expected)

    def createMixedDatabase(self) -> Path:
        database = self.root / "mixed.duckdb"
        saveBarsToDuckdb(self.barFrame(close=101.0), str(database), YAHOO_IDENTITY)
        saveBarsToDuckdb(
            self.barFrame(close=100.0),
            str(database),
            BarIdentity("databento", "ohlcv-1h", "all", "raw"),
        )
        return database

    @unittest.skipUnless(os.name == "posix", "Atomic directory exchange requires POSIX")
    def test_export_without_source_selector_rejects_mixed_providers_before_writing(
        self,
    ) -> None:
        database = self.createMixedDatabase()
        outputDirectory = self.root / "mixed-export"

        with self.assertRaisesRegex(ValueError, "multiple data identities"):
            self.runExport(database, outputDirectory)

        self.assertFalse(outputDirectory.exists())

    @unittest.skipUnless(os.name == "posix", "Atomic directory exchange requires POSIX")
    def test_provider_filter_exports_only_that_identity_with_provenance(self) -> None:
        database = self.createMixedDatabase()
        outputDirectory = self.root / "yahoo-export"

        self.runExport(database, outputDirectory, provider="yahoo")

        exported = pd.read_csv(outputDirectory / "AAPL.csv")
        self.assertEqual(len(exported), 1)
        self.assertEqual(exported.loc[0, "close"], 101.0)
        self.assertEqual(
            exported.loc[
                0, ["source", "schemaName", "session", "adjustmentBasis"]
            ].tolist(),
            ["yahoo", "ohlcv-1h", "regular", "unknown"],
        )
        declarations = loadSourceManifest(outputDirectory / SOURCE_MANIFEST_NAME)
        self.assertEqual(len(declarations), 1)
        self.assertEqual(declarations[0].timeframe, "ohlcv-1h")
        self.assertNotIn("yahoo", (outputDirectory / SOURCE_MANIFEST_NAME).read_text())

    @unittest.skipUnless(os.name == "posix", "Atomic directory exchange requires POSIX")
    def test_yahoo_export_requires_provenance_before_writing(self) -> None:
        database = self.root / "yahoo-only.duckdb"
        saveBarsToDuckdb(self.barFrame(), str(database), YAHOO_IDENTITY)
        outputDirectory = self.root / "no-provenance"

        with self.assertRaisesRegex(ValueError, "--include-provenance"):
            self.runExport(
                database, outputDirectory, provider="yahoo", includeProvenance=False
            )

        self.assertFalse(outputDirectory.exists())

    @unittest.skipUnless(os.name == "posix", "Atomic directory exchange requires POSIX")
    def test_yahoo_export_rejects_legacy_output_before_overwrite(self) -> None:
        database = self.root / "yahoo-existing.duckdb"
        saveBarsToDuckdb(self.barFrame(), str(database), YAHOO_IDENTITY)
        outputDirectory = self.root / "existing"
        outputDirectory.mkdir()
        csvPath = outputDirectory / "AAPL.csv"
        original = b"symbol,ts,open,high,low,close,volume\nAAPL,old,1,1,1,1,1\n"
        csvPath.write_bytes(original)

        with self.assertRaisesRegex(ValueError, "provenance cannot be verified"):
            self.runExport(database, outputDirectory, provider="yahoo")

        self.assertEqual(csvPath.read_bytes(), original)

    @unittest.skipUnless(os.name == "posix", "Atomic directory exchange requires POSIX")
    def test_yahoo_export_cannot_write_to_snapshot_input_directory(self) -> None:
        database = self.root / "yahoo-snapshot.duckdb"
        saveBarsToDuckdb(self.barFrame(), str(database), YAHOO_IDENTITY)
        outputDirectory = self.root / "StockData" / "Extracted"

        with (
            patch.object(GetFromDb, "_REPO_ROOT", self.root),
            self.assertRaisesRegex(ValueError, "cannot target.*StockData/Extracted"),
        ):
            self.runExport(database, outputDirectory, provider="yahoo")

        self.assertFalse(outputDirectory.exists())

    @unittest.skipUnless(os.name == "posix", "Atomic directory exchange requires POSIX")
    def test_export_rejects_switching_provider_in_an_annotated_directory(self) -> None:
        database = self.createMixedDatabase()
        outputDirectory = self.root / "provider-switch"
        self.runExport(database, outputDirectory, provider="yahoo")
        yahooCsv = outputDirectory / "AAPL.csv"
        original = yahooCsv.read_bytes()

        with self.assertRaisesRegex(ValueError, "does not match selected identity"):
            self.runExport(database, outputDirectory, provider="databento")

        self.assertEqual(yahooCsv.read_bytes(), original)

    @unittest.skipUnless(os.name == "posix", "Atomic directory exchange requires POSIX")
    def test_empty_database_preserves_existing_outputs_and_schema(self) -> None:
        database = self.root / "empty.duckdb"
        connection = duckdb.connect(str(database))
        connection.close()
        outputDirectory = self.root / "existing-empty-database"
        csvPath, csvBytes, manifestPath, manifestBytes = self.seedExistingAaplExport(
            outputDirectory
        )

        result = self.runExportCli(database, outputDirectory, ["AAPL"])

        self.assertEqual(result.returncode, 2, result.stderr)
        self.assertEqual(csvPath.read_bytes(), csvBytes)
        self.assertEqual(manifestPath.read_bytes(), manifestBytes)
        connection = duckdb.connect(str(database), read_only=True)
        tableCount = connection.execute(
            "SELECT COUNT(*) FROM information_schema.tables WHERE table_name='hourlyBars'"
        ).fetchone()[0]
        connection.close()
        self.assertEqual(tableCount, 0)

    @unittest.skipUnless(os.name == "posix", "Atomic directory exchange requires POSIX")
    def test_empty_symbol_selection_preserves_existing_outputs(self) -> None:
        database = self.root / "no-matching-symbol.duckdb"
        saveBarsToDuckdb(
            self.barFrame(symbol="MSFT"),
            str(database),
            BarIdentity("databento", "ohlcv-1h", "all", "raw"),
        )
        outputDirectory = self.root / "existing-no-match"
        csvPath, csvBytes, manifestPath, manifestBytes = self.seedExistingAaplExport(
            outputDirectory
        )

        result = self.runExportCli(database, outputDirectory, ["AAPL"])

        self.assertEqual(result.returncode, 2, result.stderr)
        self.assertEqual(csvPath.read_bytes(), csvBytes)
        self.assertEqual(manifestPath.read_bytes(), manifestBytes)

    @unittest.skipUnless(os.name == "posix", "Atomic directory exchange requires POSIX")
    def test_missing_symbol_preserves_entire_previous_generation(self) -> None:
        database = self.root / "partial-symbols.duckdb"
        saveBarsToDuckdb(
            self.barFrame(symbol="MSFT"),
            str(database),
            BarIdentity("databento", "ohlcv-1h", "all", "raw"),
        )
        outputDirectory = self.root / "existing-partial-export"
        csvPath, csvBytes, manifestPath, manifestBytes = self.seedExistingAaplExport(
            outputDirectory
        )

        result = self.runExportCli(database, outputDirectory, ["AAPL", "MSFT"])

        self.assertEqual(result.returncode, 2, result.stderr)
        self.assertEqual(csvPath.read_bytes(), csvBytes)
        self.assertFalse((outputDirectory / "MSFT.csv").exists())
        self.assertEqual(manifestPath.read_bytes(), manifestBytes)
        declarations = loadSourceManifest(manifestPath)
        aaplDeclaration = next(
            declaration
            for declaration in declarations
            if declaration.filename == "AAPL.csv"
        )
        self.assertEqual(
            aaplDeclaration.sha256,
            sourceFileDeclaration(csvPath, "ohlcv-1h").sha256,
        )


if __name__ == "__main__":
    unittest.main()