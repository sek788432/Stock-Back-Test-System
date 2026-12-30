"""Fail a platform check when registered tests or applicable cases are missing."""

import argparse
import json
from pathlib import Path
import re
import sys
import xml.etree.ElementTree as ET


REQUIRED_TESTS = {
    "bte_app_startup_smoke",
    "bte_canonical_exchange",
    "bte_backtest_frontend_tests",
    "bte_result_replay_frontend_tests",
    "bte_project_standards_tests",
    "bte_result_process_tests",
    "PathTest.encodesNonAsciiNativePathsAsUtf8",
}

QT_LOGS = {
    name: f"{name}.log" for name in (
        "bte_frontend_viewport_tests", "bte_frontend_tests",
        "bte_result_replay_frontend_tests", "bte_backtest_frontend_tests",
        "bte_python_source_editor_tests", "bte_app_shell_tests",
        "bte_result_library_requests_tests", "bte_results_frontend_tests",
        "bte_frontend_chart_tests", "bte_frontend_vm_tests",
        "bte_backtest_vm_tests", "bte_frontend_data_loader_tests",
        "bte_market_monitor_frontend_tests",
    )
}
QT_LOGS["bte_strategy_frontend_tests"] = "StrategyTest.log"
REQUIRED_TESTS.update(QT_LOGS)

DEBUG_SKIPS = {
    "ReleaseSnapshotTest.releaseSnapshotSelectionReportsOpenSelectHistoryAndSpanMetrics":
        "P04 performance sampling runs in the Release profile",
    "ResultStoreFixture.releaseAppendReportsPrepareWriteAndDurableCommitAtScale":
        "P05 performance sampling runs in the Release profile",
}

WINDOWS_SKIPS = {
    "RuntimeProfileTest.reportsRuntimeFileOpenStatAndMappingFailuresWithoutLeakingDescriptors":
        "Runtime file system calls are unavailable on this platform.",
    "RuntimeProfileTest.verifiesHashesForEmptyInstalledFiles":
        "Managed runtime file hashing requires POSIX.",
    "RuntimeProfileTest.rejectsUnmanifestedRuntimeFiles":
        "Managed runtime file hashing requires POSIX.",
    "SegmentRetentionTest.releaseReportsActiveSegmentDirectoryInspectionErrors":
        "POSIX directory mode bits do not deny Windows directory traversal.",
    "SegmentRetentionTest.releaseReportsTrashDirectoryInspectionErrorsAndRetainsReferences":
        "POSIX directory mode bits do not deny Windows directory traversal.",
}

QT_SKIPS = {
    ("bte_backtest_frontend_tests",
     "BacktestTabTest::managedPythonRunCanBeSavedAndReplayedThroughTheGui"):
        {"Managed Python runtime is only available in the managed profile."},
    ("bte_backtest_vm_tests",
     "BacktestSessionVmTest::persistedPythonRunCanBeSavedAndReplayed"):
        {"The managed Python runtime profile is not enabled in this build."},
    ("bte_result_replay_frontend_tests", "ResultReplayTabTest::p03ReleaseInteractionSamples"):
        {"P03 timing measurements require an optimized Release build.",
         "Set BTE_RUN_P03_BENCHMARK=1 to run P03 timing measurements."},
    ("bte_result_replay_frontend_tests",
     "ResultReplayTabTest::fiftyThousandBarClusteredFillReplayReportsReleaseTimings"):
        {"P03 performance sampling runs in the Release profile"},
    ("bte_market_monitor_frontend_tests",
     "MarketMonitorTabTest::stopsTrappedAndIgnoredTermChildrenWithinBound"):
        {"POSIX signals required"},
}

PYTHON_SKIP_REASONS = {
    "Clang is not installed",
    "clang++ resolves to a non-Clang compiler",
    "GNU C++ is not installed",
}

WINDOWS_PYTHON_SKIP_REASONS = {
    "Unix developer shell entry points and executable permissions",
    "RunTest.sh is the Unix developer entry point",
    "The GCC and Clang coverage probes use the supported Unix quality toolchains",
    "Atomic directory exchange requires POSIX",
    "POSIX subprocess and signal tests require POSIX",
}


def expected_ctest_skip(name: str, output: str, platform: str) -> bool:
    if name in DEBUG_SKIPS:
        return DEBUG_SKIPS[name] in output
    if name == "RuntimeProfileTest.discoversTheInstalledProfileFromApplicationResources":
        return platform != "macOS" and "Managed runtime discovery requires macOS arm64." in output
    if name.startswith("ManagedWorkerProcessTest."):
        if platform != "macOS" and "Descriptor-scoped SIGPIPE suppression is Darwin-specific." in output:
            return True
    if platform != "Windows":
        return False
    if name in WINDOWS_SKIPS:
        return WINDOWS_SKIPS[name] in output
    if name.startswith(("ManagedWorkerProcessTest.", "PythonWorkerBootstrapTest.", "PythonWorkerStrategyTest.")):
        return any(reason in output for reason in (
            "POSIX worker process fixture is unavailable on this platform.",
            "POSIX shared memory is unavailable on this platform.",
            "POSIX worker process setup is unavailable on this platform.",
            "POSIX process-group support is unavailable on this platform.",
            "POSIX process support is unavailable on this platform.",
            "POSIX worker process support is unavailable on this platform.",
            "Python worker bootstrap requires POSIX descriptor passing.",
            "Python Strategy workers require POSIX descriptor passing.",
        ))
    return False


def validate(inventory: dict, report: ET.Element, platform: str,
             qt_log_directory: Path) -> list[str]:
    errors = []
    registered = [test["name"] for test in inventory["tests"]]
    cases = report.findall(".//testcase")
    reported = [case.get("name", "") for case in cases]
    if not registered or len(set(registered)) != len(registered):
        errors.append("CTest inventory is empty or contains duplicate names")
    if not REQUIRED_TESTS.issubset(registered):
        errors.append(f"Missing required tests: {sorted(REQUIRED_TESTS - set(registered))}")
    if len(set(reported)) != len(reported) or set(registered) != set(reported):
        errors.append(f"CTest report differs from inventory (missing: {sorted(set(registered) - set(reported))}; unexpected: {sorted(set(reported) - set(registered))})")
    for case in cases:
        name = case.get("name", "")
        output = case.findtext("system-out", "")
        if case.find("failure") is not None or case.find("error") is not None:
            errors.append(f"Failed test: {name}")
        if case.find("skipped") is not None or case.get("status") != "run":
            if not expected_ctest_skip(name, output, platform):
                errors.append(f"Unexpected CTest skip: {name}")
        if name in QT_LOGS:
            try:
                output = (qt_log_directory / QT_LOGS[name]).read_text(encoding="utf-8-sig")
            except (OSError, UnicodeError) as error:
                errors.append(f"Missing or invalid Qt log for {name}: {error}")
                continue
            totals = re.search(
                r"^Totals:\s*(\d+) passed,\s*(\d+) failed,\s*(\d+) skipped,\s*(\d+) blacklisted(?:,.*)?$",
                output, re.MULTILINE,
            )
            skips = re.findall(r"^SKIP\s*:.*$", output, re.MULTILINE)
            if ("Start testing of " not in output or "Finished testing of " not in output
                    or not totals or int(totals[1]) == 0 or int(totals[2]) != 0
                    or int(totals[3]) != len(skips) or int(totals[4]) != 0):
                errors.append(f"Incomplete Qt log for {name}")
                continue
            for skip in skips:
                match = re.fullmatch(r"SKIP\s*:\s*([\w]+::[\w]+)\([^)]*\)(?:\s+(.*))?", skip.strip())
                function, reason = (match[1], match[2] or "") if match else ("", "")
                if reason not in QT_SKIPS.get((name, function), set()):
                    errors.append(f"Unexpected Qt test skip in {name}: {skip.strip()}")
        if name == "bte_project_standards_tests":
            if not (re.search(r"^Ran [1-9]\d* tests? in ", output, re.MULTILINE)
                    and re.search(r"^OK(?: \(.*\))?\s*$", output, re.MULTILINE)):
                errors.append("Incomplete Python standards test output")
            for reason in re.findall(r"\.\.\. skipped ['\"](.+)['\"]\s*$", output, re.MULTILINE):
                if (reason not in PYTHON_SKIP_REASONS
                        and not reason.startswith("offline runtime artifacts are not cached:")
                        and not (platform == "Windows" and reason in WINDOWS_PYTHON_SKIP_REASONS)):
                    errors.append(f"Unexpected Python test skip: {reason}")
    return errors


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--inventory", required=True, type=Path)
    parser.add_argument("--report", required=True, type=Path)
    parser.add_argument("--qt-log-directory", required=True, type=Path)
    parser.add_argument("--platform", required=True, choices=("Linux", "macOS", "Windows"))
    args = parser.parse_args()
    inventory = json.loads(args.inventory.read_text(encoding="utf-8-sig"))
    report = ET.parse(args.report).getroot()
    errors = validate(inventory, report, args.platform, args.qt_log_directory)
    if errors:
        print("\n".join(errors), file=sys.stderr)
        return 1
    print(f"Every registered platform test is accounted for ({len(inventory['tests'])} tests).")
    return 0


if __name__ == "__main__":
    sys.exit(main())
