"""Behavior tests for platform test reporting and applicability checks."""

import importlib.util
from pathlib import Path
import tempfile
import unittest
import xml.etree.ElementTree as ET


ROOT = Path(__file__).resolve().parents[3]
spec = importlib.util.spec_from_file_location(
    "CheckPlatformTestReport", ROOT / "Tools/CheckPlatformTestReport.py"
)
report_tool = importlib.util.module_from_spec(spec)
spec.loader.exec_module(report_tool)


class PlatformTestReportTest(unittest.TestCase):
    def setUp(self):
        self.logs = tempfile.TemporaryDirectory()
        self.addCleanup(self.logs.cleanup)
        self.log_directory = Path(self.logs.name)
        self.inventory = {"tests": []}
        self.report = ET.Element("testsuite")
        for name in sorted(report_tool.REQUIRED_TESTS):
            self.add_case(name)

    def add_case(self, name, skip_reason=None):
        self.inventory["tests"].append({"name": name})
        case = ET.SubElement(self.report, "testcase", {
            "name": name, "status": "notrun" if skip_reason else "run"
        })
        if skip_reason:
            ET.SubElement(case, "skipped")
            ET.SubElement(case, "system-out").text = skip_reason
        elif name == "bte_project_standards_tests":
            ET.SubElement(case, "system-out").text = "Ran 1 test in 0.1s\n\nOK\n"
        if name in report_tool.QT_LOGS:
            (self.log_directory / report_tool.QT_LOGS[name]).write_text(
                "Start testing of Example\nTotals: 1 passed, 0 failed, 0 skipped, 0 blacklisted\nFinished testing of Example\n",
                encoding="utf-8",
            )
        return case

    def validate(self, inventory, report, platform):
        return report_tool.validate(inventory, report, platform, self.log_directory)

    def test_complete_report_passes_with_documented_debug_skip(self):
        self.add_case(
            "ReleaseSnapshotTest.releaseSnapshotSelectionReportsOpenSelectHistoryAndSpanMetrics",
            "P04 performance sampling runs in the Release profile",
        )
        self.assertEqual(self.validate(self.inventory, self.report, "Linux"), [])

    def test_wrong_platform_or_unexplained_skip_fails(self):
        name = "ManagedWorkerProcessTest.reportsSpawnSetupFailuresAndReleasesEveryDescriptor"
        self.add_case(name, "POSIX worker process setup is unavailable on this platform.")
        self.assertEqual(self.validate(self.inventory, self.report, "Windows"), [])
        self.assertIn(f"Unexpected CTest skip: {name}", self.validate(self.inventory, self.report, "macOS"))
        self.add_case("UnexpectedTest.skipped", "unexplained")
        self.assertIn("Unexpected CTest skip: UnexpectedTest.skipped", self.validate(self.inventory, self.report, "Windows"))

    def test_managed_runtime_platform_skip_is_explicit(self):
        name = "RuntimeProfileTest.discoversTheInstalledProfileFromApplicationResources"
        self.add_case(name, "Managed runtime discovery requires macOS arm64.")
        self.assertEqual(self.validate(self.inventory, self.report, "Linux"), [])
        self.assertEqual(self.validate(self.inventory, self.report, "Windows"), [])
        self.assertIn(f"Unexpected CTest skip: {name}", self.validate(self.inventory, self.report, "macOS"))

    def test_empty_or_missing_report_cannot_pass(self):
        self.assertTrue(self.validate({"tests": []}, ET.Element("testsuite"), "Linux"))
        self.report.remove(self.report[0])
        self.assertTrue(self.validate(self.inventory, self.report, "Linux"))

    def test_nested_qt_and_python_skips_are_checked(self):
        (self.log_directory / report_tool.QT_LOGS["bte_backtest_frontend_tests"]).write_text(
            "Start testing of BacktestTest\nSKIP   : BacktestTest::workflow() unexplained\n"
            "Totals: 1 passed, 0 failed, 1 skipped, 0 blacklisted\nFinished testing of BacktestTest\n", encoding="utf-8",
        )
        python = self.report.find("./testcase[@name='bte_project_standards_tests']")
        python.find("system-out").text += "test_data (...) ... skipped 'DataFetcher dependencies are not installed'\n"
        errors = self.validate(self.inventory, self.report, "Linux")
        self.assertTrue(any("Unexpected Qt test skip in bte_backtest_frontend_tests" in error
                            for error in errors))
        self.assertIn("Unexpected Python test skip: DataFetcher dependencies are not installed", errors)

    def test_known_qt_reason_cannot_skip_another_function_or_hide_empty_reason(self):
        log = self.log_directory / report_tool.QT_LOGS["bte_backtest_frontend_tests"]
        log.write_text(
            "Start testing of BacktestTabTest\n"
            "SKIP   : BacktestTabTest::unexpectedFunction() Managed Python runtime is only available in the managed profile.\n"
            "SKIP   : BacktestTabTest::anotherFunction()\n"
            "Totals: 1 passed, 0 failed, 2 skipped, 0 blacklisted\n"
            "Finished testing of BacktestTabTest\n", encoding="utf-8",
        )
        errors = self.validate(self.inventory, self.report, "Linux")
        self.assertEqual(sum("Unexpected Qt test skip in bte_backtest_frontend_tests" in error
                             for error in errors), 2)

    def test_qt_suite_with_no_passing_tests_cannot_pass(self):
        log = self.log_directory / report_tool.QT_LOGS["bte_backtest_frontend_tests"]
        log.write_text(
            "Start testing of BacktestTabTest\n"
            "SKIP   : BacktestTabTest::managedPythonRunCanBeSavedAndReplayedThroughTheGui() Managed Python runtime is only available in the managed profile.\n"
            "Totals: 0 passed, 0 failed, 1 skipped, 0 blacklisted\n"
            "Finished testing of BacktestTabTest\n", encoding="utf-8",
        )
        self.assertIn("Incomplete Qt log for bte_backtest_frontend_tests",
                      self.validate(self.inventory, self.report, "Linux"))

    def test_only_documented_qt_function_skips_are_accepted(self):
        log = self.log_directory / report_tool.QT_LOGS["bte_backtest_frontend_tests"]
        output = (
            "Start testing of BacktestTabTest\n"
            "SKIP   : BacktestTabTest::managedPythonRunCanBeSavedAndReplayedThroughTheGui() "
            "Managed Python runtime is only available in the managed profile.\n"
            "Totals: 3 passed, 0 failed, 1 skipped, 0 blacklisted\nFinished testing of BacktestTabTest\n"
        )
        log.write_text(output, encoding="utf-8")
        self.assertEqual(self.validate(self.inventory, self.report, "Linux"), [])
        log.write_text(output.replace("1 skipped", "2 skipped"), encoding="utf-8")
        self.assertIn("Incomplete Qt log for bte_backtest_frontend_tests",
                      self.validate(self.inventory, self.report, "Linux"))

    def test_blacklisted_qt_cases_cannot_pass(self):
        log = self.log_directory / report_tool.QT_LOGS["bte_backtest_frontend_tests"]
        log.write_text(
            "Start testing of BacktestTabTest\n"
            "Totals: 3 passed, 0 failed, 0 skipped, 1 blacklisted, 20ms\n"
            "Finished testing of BacktestTabTest\n", encoding="utf-8",
        )
        self.assertIn("Incomplete Qt log for bte_backtest_frontend_tests",
                      self.validate(self.inventory, self.report, "Linux"))

    def test_empty_python_discovery_cannot_pass(self):
        python = self.report.find("./testcase[@name='bte_project_standards_tests']")
        python.find("system-out").text = "Ran 0 tests in 0.0s\n\nOK\n"
        self.assertIn("Incomplete Python standards test output",
                      self.validate(self.inventory, self.report, "Linux"))

    def test_missing_or_truncated_logs_cannot_pass(self):
        log = self.log_directory / report_tool.QT_LOGS["bte_backtest_frontend_tests"]
        log.unlink()
        self.assertTrue(any("Missing or invalid Qt log" in error
                            for error in self.validate(self.inventory, self.report, "Linux")))
        log.write_text("Start testing of BacktestTest\n", encoding="utf-8")
        python = self.report.find("./testcase[@name='bte_project_standards_tests']")
        python.find("system-out").text = "[This part of the test output was removed]"
        errors = self.validate(self.inventory, self.report, "Linux")
        self.assertIn("Incomplete Qt log for bte_backtest_frontend_tests", errors)
        self.assertIn("Incomplete Python standards test output", errors)

    def test_duplicate_or_failed_case_cannot_pass(self):
        duplicate = self.add_case("bte_canonical_exchange")
        ET.SubElement(duplicate, "failure")
        errors = self.validate(self.inventory, self.report, "Linux")
        self.assertIn("CTest inventory is empty or contains duplicate names", errors)
        self.assertIn("Failed test: bte_canonical_exchange", errors)

    def test_market_monitor_windows_posix_skips_are_explicit(self):
        log = self.log_directory / report_tool.QT_LOGS["bte_market_monitor_frontend_tests"]
        log.write_text(
            "Start testing of MarketMonitorTabTest\n"
            "SKIP   : MarketMonitorTabTest::stopsTrappedAndIgnoredTermChildrenWithinBound() POSIX signals required\n"
            "Totals: 11 passed, 0 failed, 1 skipped, 0 blacklisted\n"
            "Finished testing of MarketMonitorTabTest\n",
            encoding="utf-8",
        )
        python = self.report.find("./testcase[@name='bte_project_standards_tests']")
        python.find("system-out").text += (
            "test_cli (...) ... skipped 'POSIX subprocess and signal tests require POSIX'\n"
        )
        self.assertEqual(self.validate(self.inventory, self.report, "Windows"), [])
        self.assertIn(
            "Unexpected Python test skip: POSIX subprocess and signal tests require POSIX",
            self.validate(self.inventory, self.report, "Linux"),
        )
