"""Behavior tests for platform test reporting and applicability checks."""

import importlib.util
from pathlib import Path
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
        return case

    def test_complete_report_passes_with_documented_debug_skip(self):
        self.add_case(
            "ReleaseSnapshotTest.releaseSnapshotSelectionReportsOpenSelectHistoryAndSpanMetrics",
            "P04 performance sampling runs in the Release profile",
        )
        self.assertEqual(report_tool.validate(self.inventory, self.report, "Linux"), [])

    def test_wrong_platform_or_unexplained_skip_fails(self):
        name = "ManagedWorkerProcessTest.reportsSpawnSetupFailuresAndReleasesEveryDescriptor"
        self.add_case(name, "POSIX worker process setup is unavailable on this platform.")
        self.assertEqual(report_tool.validate(self.inventory, self.report, "Windows"), [])
        self.assertIn(f"Unexpected CTest skip: {name}", report_tool.validate(self.inventory, self.report, "macOS"))
        self.add_case("UnexpectedTest.skipped", "unexplained")
        self.assertIn("Unexpected CTest skip: UnexpectedTest.skipped", report_tool.validate(self.inventory, self.report, "Windows"))

    def test_managed_runtime_platform_skip_is_explicit(self):
        name = "RuntimeProfileTest.discoversTheInstalledProfileFromApplicationResources"
        self.add_case(name, "Managed runtime discovery requires macOS arm64.")
        self.assertEqual(report_tool.validate(self.inventory, self.report, "Linux"), [])
        self.assertEqual(report_tool.validate(self.inventory, self.report, "Windows"), [])
        self.assertIn(f"Unexpected CTest skip: {name}", report_tool.validate(self.inventory, self.report, "macOS"))

    def test_empty_or_missing_report_cannot_pass(self):
        self.assertTrue(report_tool.validate({"tests": []}, ET.Element("testsuite"), "Linux"))
        self.report.remove(self.report[0])
        self.assertTrue(report_tool.validate(self.inventory, self.report, "Linux"))

    def test_nested_qt_and_python_skips_are_checked(self):
        qt = self.report.find("./testcase[@name='bte_backtest_frontend_tests']")
        ET.SubElement(qt, "system-out").text = "SKIP   : BacktestTest::workflow() unexplained"
        python = self.report.find("./testcase[@name='bte_project_standards_tests']")
        ET.SubElement(python, "system-out").text = "test_data (...) ... skipped 'DataFetcher dependencies are not installed'"
        errors = report_tool.validate(self.inventory, self.report, "Linux")
        self.assertIn("Unexpected Qt test skip in bte_backtest_frontend_tests: unexplained", errors)
        self.assertIn("Unexpected Python test skip: DataFetcher dependencies are not installed", errors)

    def test_duplicate_or_failed_case_cannot_pass(self):
        duplicate = self.add_case("bte_canonical_exchange")
        ET.SubElement(duplicate, "failure")
        errors = report_tool.validate(self.inventory, self.report, "Linux")
        self.assertIn("CTest inventory is empty or contains duplicate names", errors)
        self.assertIn("Failed test: bte_canonical_exchange", errors)
