"""Behavior tests for CI analysis and changed-coverage helpers."""

from __future__ import annotations

import importlib.util
import json
import re
import subprocess
import tempfile
import unittest
from argparse import Namespace
from pathlib import Path
from types import SimpleNamespace
from unittest import mock


REPOSITORY_ROOT = Path(__file__).resolve().parents[3]
CI_WORKFLOW = REPOSITORY_ROOT / ".github/workflows/ci.yml"
ROOT_CMAKE = REPOSITORY_ROOT / "CMakeLists.txt"
WORKFLOW_TEXT = CI_WORKFLOW.read_text(encoding="utf-8")
IWYU_MAPPINGS = json.loads(
    (REPOSITORY_ROOT / "Tools/Iwyu.imp").read_text(encoding="utf-8")
)
COVERAGE_REQUIREMENTS = (
    REPOSITORY_ROOT / "Tools/CoverageRequirements.txt"
).read_text(encoding="utf-8")
RUN_QUALITY_TEXT = (REPOSITORY_ROOT / "RunQuality.sh").read_text(encoding="utf-8")


def load_tool(name: str):
    specification = importlib.util.spec_from_file_location(name, REPOSITORY_ROOT / "Tools" / f"{name}.py")
    module = importlib.util.module_from_spec(specification)
    assert specification.loader is not None
    specification.loader.exec_module(module)
    return module


static_analysis = load_tool("RunStaticAnalysis")
branch_coverage = load_tool("CheckDiffBranchCoverage")


class CiWorkflowSecurityTest(unittest.TestCase):
    def setUp(self) -> None:
        self.workflow = CI_WORKFLOW.read_text(encoding="utf-8")

    def test_external_actions_are_pinned_to_full_commit_shas(self) -> None:
        action_references = re.findall(
            r"^\s*uses:\s+([^#\s]+)", self.workflow, flags=re.MULTILINE
        )

        self.assertGreater(len(action_references), 0)
        for reference in action_references:
            with self.subTest(reference=reference):
                self.assertRegex(reference, r"^[^@]+@[0-9a-f]{40}$")

    def test_fetchcontent_dependencies_are_pinned_to_full_commit_shas(self) -> None:
        revisions = re.findall(
            r"^\s*GIT_TAG\s+([^\s)]+)",
            ROOT_CMAKE.read_text(encoding="utf-8"),
            flags=re.MULTILINE,
        )

        self.assertGreater(len(revisions), 0)
        for revision in revisions:
            with self.subTest(revision=revision):
                self.assertRegex(revision, r"^[0-9a-f]{40}$")

    def test_cmake_targets_do_not_repeat_source_entries(self) -> None:
        cmake_files = [
            path
            for path in REPOSITORY_ROOT.rglob("CMakeLists.txt")
            if "Output" not in path.parts
        ]

        for path in cmake_files:
            target_commands = re.findall(
                r"add_(?:executable|library)\s*\((.*?)\)",
                path.read_text(encoding="utf-8"),
                flags=re.DOTALL,
            )
            for command in target_commands:
                entries = re.findall(
                    r"[^\s()]+\.(?:c|cc|cpp|cxx|h|hh|hpp|hxx)", command
                )
                with self.subTest(path=path, target=command.split()[0]):
                    self.assertEqual(
                        len(entries),
                        len(set(entries)),
                        f"duplicate source entry in {path}",
                    )

    def test_checkout_steps_do_not_persist_credentials(self) -> None:
        step_blocks = re.findall(
            r"(?ms)^\s{6}- name:.*?(?=^\s{6}- name:|^\s{2}[a-z-]+:|\Z)",
            self.workflow,
        )
        checkout_blocks = [
            block for block in step_blocks if "actions/checkout@" in block
        ]

        self.assertGreater(len(checkout_blocks), 0)
        for block in checkout_blocks:
            with self.subTest(block=block):
                self.assertIn("persist-credentials: false", block)

    def test_coverage_dependencies_require_locked_hashes(self) -> None:
        self.assertIn("--only-binary=:all:", self.workflow)
        self.assertIn("--require-hashes", self.workflow)
        self.assertIn("--requirement Tools/CoverageRequirements.txt", self.workflow)

    def test_artifact_uploads_use_the_pinned_node24_release(self) -> None:
        self.assertIn(
            "actions/upload-artifact@b7c566a772e6b6bfb58ed0dc250532a479d7789f",
            self.workflow,
        )
        self.assertNotIn("actions/upload-artifact@ea165f8d65b6e75b540449e92b4886f43607fa02", self.workflow)

    def test_project_standards_uses_pinned_clang_format_18(self) -> None:
        standards_job = self.workflow.split("  project-standards:", 1)[1].split(
            "  static-analysis:", 1
        )[0]

        self.assertIn("clang-format-18=1:18.1.3-1ubuntu1", standards_job)
        self.assertIn("--full-tree", standards_job)
        self.assertIn("--clang-format", standards_job)

    def test_sanitizer_matrix_is_pinned_and_merge_blocking(self) -> None:
        sanitizer_job = self.workflow.split("  sanitizers:", 1)[1].split(
            "  merge-gate:", 1
        )[0]
        merge_gate = self.workflow.split("  merge-gate:", 1)[1]

        self.assertIn("clang-18=1:18.1.3-1ubuntu1", sanitizer_job)
        self.assertIn("libclang-rt-18-dev=1:18.1.3-1ubuntu1", sanitizer_job)
        self.assertIn("- dev-sanitize", sanitizer_job)
        self.assertIn("- dev-tsan", sanitizer_job)
        self.assertIn('ASAN_OPTIONS: detect_leaks=1:halt_on_error=1', sanitizer_job)
        self.assertIn("- sanitizers", merge_gate)
        self.assertIn("needs.sanitizers.result", merge_gate)

    def test_main_push_uses_a_post_merge_status_name(self) -> None:
        merge_gate = self.workflow.split("  merge-gate:", 1)[1]

        self.assertIn(
            "name: ${{ github.event_name == 'push' && 'Post-merge verification' "
            "|| 'Merge gate (all required checks)' }}",
            merge_gate,
        )

    def test_macos_ci_repeats_the_spawn_failure_regression_before_merge(self) -> None:
        all_tests = self.workflow.split("  all-tests:", 1)[1].split(
            "  project-standards:", 1
        )[0]

        self.assertIn("if: matrix.os == 'macos-15'", all_tests)
        self.assertIn("name: Repeat macOS spawn setup failure test", all_tests)
        self.assertIn(
            "--tests-regex '^ManagedWorkerProcessTest\\."
            "reportsSpawnSetupFailuresAndReleasesEveryDescriptor$'",
            all_tests,
        )
        self.assertIn("--no-tests=error", all_tests)
        self.assertIn("--repeat until-fail:3", all_tests)
        self.assertIn("--output-on-failure", all_tests)
        self.assertLess(
            all_tests.index("ctest --preset qt-dev --no-tests=error --output-on-failure"),
            all_tests.index("name: Repeat macOS spawn setup failure test"),
        )

    def test_windows_development_job_uses_consistent_native_configuration(self) -> None:
        windows_job = self.workflow.split("  windows-tests:", 1)[1].split(
            "  project-standards:", 1
        )[0]
        presets = json.loads((REPOSITORY_ROOT / "CMakePresets.json").read_text())
        configure = next(
            preset for preset in presets["configurePresets"]
            if preset["name"] == "qt-dev-windows"
        )
        build = next(
            preset for preset in presets["buildPresets"]
            if preset["name"] == "qt-dev-windows"
        )
        test = next(
            preset for preset in presets["testPresets"]
            if preset["name"] == "qt-dev-windows"
        )

        self.assertEqual(configure["generator"], "Visual Studio 17 2022")
        self.assertEqual(configure["architecture"], "x64")
        self.assertEqual(configure["cacheVariables"]["VCPKG_TARGET_TRIPLET"], "x64-windows")
        self.assertEqual(build["configuration"], test["configuration"])
        self.assertEqual(test["execution"]["noTestsAction"], "error")
        for required in (
            "runs-on: windows-2025",
            "-G 'Visual Studio 18 2026'",
            "bootstrap-vcpkg.bat",
            "win64_msvc2022_64",
            "-DCMAKE_COMPILE_WARNING_AS_ERROR=ON",
            "cmake --build --preset qt-dev-windows --config Release --parallel",
            "ctest --preset qt-dev-windows -C Release --show-only=json-v1",
            "ctest --preset qt-dev-windows -C Release --no-tests=error",
            "BTE_REQUIRE_DATAFETCHER_TEST_DEPENDENCIES",
            "if: always()",
            "CTestResults.xml",
        ):
            with self.subTest(required=required):
                self.assertIn(required, windows_job)

    def test_all_platforms_and_exchange_are_required_by_the_aggregate(self) -> None:
        platform_job = self.workflow.split("  all-tests:", 1)[1].split(
            "  windows-tests:", 1
        )[0]
        exchange_job = self.workflow.split("  canonical-exchange:", 1)[1].split(
            "  project-standards:", 1
        )[0]
        windows_11_job = self.workflow.split("  windows-11-emulation:", 1)[1].split(
            "  canonical-exchange:", 1
        )[0]
        merge_gate = self.workflow.split("  merge-gate:", 1)[1]
        for platform in ("ubuntu-22.04", "ubuntu-24.04", "macos-15"):
            self.assertIn(f"- {platform}", platform_job)
            self.assertIn(platform, exchange_job)
        self.assertIn("windows-2025", exchange_job)
        self.assertIn("--config Release --target bte_canonical_exchange_tests", exchange_job)
        self.assertIn("Tests/Release/bte_canonical_exchange_tests.exe", exchange_job)
        self.assertIn("needs: [all-tests, windows-tests]", exchange_job)
        self.assertIn("runs-on: windows-11-arm", windows_11_job)
        self.assertNotIn("\n    if:", windows_11_job)
        self.assertIn("Tools/CheckPlatformTestReport.py", windows_11_job)
        self.assertIn("--platform Windows", windows_11_job)
        self.assertIn("if: always()", merge_gate)
        for job in ("all-tests", "windows-tests", "windows-11-emulation", "canonical-exchange"):
            with self.subTest(job=job):
                self.assertIn(f"- {job}", merge_gate)
                self.assertIn(f"needs.{job}.result != 'success'", merge_gate)
                self.assertIn(f"needs.{job}.result == 'success'", merge_gate)


class StaticAnalysisToolTest(unittest.TestCase):
    def test_static_analysis_allows_time_for_the_full_tool_chain(self) -> None:
        job = WORKFLOW_TEXT.split("  static-analysis:", 1)[1].split(
            "  coverage:", 1
        )[0]
        timeout = re.search(r"^\s+timeout-minutes:\s*(\d+)\s*$", job, re.MULTILINE)
        self.assertIsNotNone(timeout)
        self.assertGreaterEqual(int(timeout.group(1)), 60)
        for command in (
            "RunStaticAnalysis.py clang-tidy",
            "RunStaticAnalysis.py cppcheck",
            "RunStaticAnalysis.py iwyu",
            "scan-build-18 --use-analyzer=",
        ):
            with self.subTest(command=command):
                self.assertIn(command, job)

    def test_iwyu_maps_platform_headers_to_portable_public_includes(self) -> None:
        mappings = {tuple(entry["include"]) for entry in IWYU_MAPPINGS}
        expected = {
            ("<QtCore/qdebug.h>", "private", "<QDebug>", "public"),
            ("<QtCore/qlogging.h>", "private", "<QDebug>", "public"),
            ("<QtCore/qstringliteral.h>", "private", "<QString>", "public"),
            ("<qcoreevent.h>", "private", "<QEvent>", "public"),
            ("<qoverload.h>", "private", "<QObject>", "public"),
            ("<qstringliteral.h>", "private", "<QString>", "public"),
            ("<qtmetamacros.h>", "private", "<QObject>", "public"),
            ("<qtypes.h>", "private", "<QtGlobal>", "public"),
            ("<QtWidgets/qtabwidget.h>", "private", "<QTabWidget>", "public"),
            ("<QtWidgets/qwidget.h>", "private", "<QWidget>", "public"),
        }

        self.assertTrue(expected.issubset(mappings))

    def test_workflow_uses_supported_scan_build_probe(self) -> None:
        self.assertIn("scan-build-18 --help | sed -n '1p'", WORKFLOW_TEXT)
        self.assertNotIn("scan-build-18 --version", WORKFLOW_TEXT)

    def test_workflow_materializes_generated_sources_before_cppcheck(self) -> None:
        build = WORKFLOW_TEXT.index("cmake --build --preset analysis --parallel")
        cppcheck = WORKFLOW_TEXT.index(
            "python3 Tools/RunStaticAnalysis.py cppcheck"
        )

        self.assertLess(build, cppcheck)

    def test_every_workflow_event_analyzes_every_project_translation_unit(self) -> None:
        static_analysis_job = WORKFLOW_TEXT.split("  static-analysis:", 1)[1].split(
            "  coverage:", 1
        )[0]
        self.assertNotIn("analysis_arguments=()", static_analysis_job)
        self.assertNotIn("--base", static_analysis_job)
        self.assertNotIn("--head", static_analysis_job)
        for analyzer in ("clang-tidy", "cppcheck", "iwyu"):
            with self.subTest(analyzer=analyzer):
                self.assertIn(
                    f"run: python3 Tools/RunStaticAnalysis.py {analyzer}",
                    static_analysis_job,
                )

    def test_compilation_units_keep_only_project_sources_and_remove_duplicates(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            source = root / "Src/Core/Bar.cpp"
            source.parent.mkdir(parents=True)
            source.touch()
            external = root / "Output/_deps/gtest.cpp"
            external.parent.mkdir(parents=True)
            external.touch()
            database = root / "compile_commands.json"
            database.write_text(
                json.dumps(
                    [
                        {"directory": str(root), "file": str(source)},
                        {"directory": str(root), "file": str(source)},
                        {"directory": str(root), "file": str(external)},
                    ]
                ),
                encoding="utf-8",
            )

            self.assertEqual(static_analysis.compilation_units(database, root), [source.resolve()])

    def test_cli_does_not_offer_changed_translation_unit_filtering(self) -> None:
        completed = subprocess.run(
            ["python3", REPOSITORY_ROOT / "Tools/RunStaticAnalysis.py", "--help"],
            check=True,
            capture_output=True,
            text=True,
        )

        self.assertNotIn("--base", completed.stdout)
        self.assertNotIn("--head", completed.stdout)

    def test_cli_rejects_obsolete_changed_translation_unit_filtering(self) -> None:
        completed = subprocess.run(
            [
                "python3",
                REPOSITORY_ROOT / "Tools/RunStaticAnalysis.py",
                "clang-tidy",
                "--base",
                "base",
                "--head",
                "head",
            ],
            check=False,
            capture_output=True,
            text=True,
        )

        self.assertEqual(completed.returncode, 2)
        self.assertIn("unrecognized arguments: --base base --head head", completed.stderr)

    def test_main_forwards_every_project_translation_unit(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            build_directory = root / "Output/analysis"
            build_directory.mkdir(parents=True)
            sources = [
                root / "Src/Core/Bar.cpp",
                root / "Src/Data/CsvBarStream.cpp",
            ]
            for source in sources:
                source.parent.mkdir(parents=True, exist_ok=True)
                source.touch()
            (build_directory / "compile_commands.json").write_text(
                json.dumps(
                    [
                        {"directory": str(root), "file": str(source)}
                        for source in sources
                    ]
                ),
                encoding="utf-8",
            )
            arguments = SimpleNamespace(tool="clang-tidy", build_dir=build_directory)
            completed = mock.Mock(returncode=0)

            with (
                mock.patch.object(static_analysis, "REPOSITORY_ROOT", root),
                mock.patch.object(
                    static_analysis, "parse_arguments", return_value=arguments
                ),
                mock.patch.object(
                    static_analysis,
                    "analyzer_command",
                    return_value=["clang-tidy"],
                ) as command,
                mock.patch.object(
                    static_analysis.subprocess, "run", return_value=completed
                ),
            ):
                self.assertEqual(static_analysis.main(), 0)

            command.assert_called_once_with(
                "clang-tidy",
                build_directory.resolve(),
                [source.resolve() for source in sources],
            )

    @mock.patch.object(static_analysis.shutil, "which", return_value=None)
    def test_missing_analyzer_is_reported(self, unused_which: mock.Mock) -> None:
        with self.assertRaisesRegex(RuntimeError, "required command not found"):
            static_analysis.find_command(("missing-tool",))

    @mock.patch.object(static_analysis.shutil, "which", return_value="/usr/bin/clang-tidy-18")
    def test_clang_tidy_command_uses_requested_database(self, unused_which: mock.Mock) -> None:
        build_directory = Path("/tmp/build")
        source = Path("/tmp/repository/Src/Bar.cpp")

        command = static_analysis.analyzer_command("clang-tidy", build_directory, [source])

        self.assertEqual(command, ["/usr/bin/clang-tidy-18", "-p", str(build_directory), str(source)])

    @mock.patch.object(static_analysis.shutil, "which", return_value="/usr/bin/cppcheck")
    def test_cppcheck_command_uses_database_and_repository_suppressions(
        self, unused_which: mock.Mock
    ) -> None:
        build_directory = Path("/tmp/build")
        source = Path("/tmp/repository/Src/Bar.cpp")
        command = static_analysis.analyzer_command("cppcheck", build_directory, [source])

        self.assertIn(f"--project={build_directory / 'compile_commands.json'}", command)
        self.assertIn("--error-exitcode=1", command)
        self.assertIn(f"--file-filter={source}", command)
        self.assertTrue(command[-1].endswith("Cppcheck.suppressions"))

    @mock.patch.object(static_analysis.shutil, "which", return_value="/usr/bin/iwyu_tool.py")
    def test_iwyu_command_uses_mapping_and_finding_exit_code(self, unused_which: mock.Mock) -> None:
        source = Path("/tmp/repository/Src/Bar.cpp")
        command = static_analysis.analyzer_command("iwyu", Path("/tmp/build"), [source])

        self.assertIn(str(source), command)
        self.assertIn(f"--mapping_file={static_analysis.REPOSITORY_ROOT / 'Tools/Iwyu.imp'}", command)
        self.assertIn("--no_fwd_decls", command)
        self.assertEqual(command[-2:], ["-Xiwyu", "--error=1"])

    def test_unsupported_analyzer_is_rejected(self) -> None:
        with self.assertRaisesRegex(ValueError, "unsupported analyzer"):
            static_analysis.analyzer_command("unknown", Path("/tmp/build"), [])

    def test_main_rejects_missing_compilation_database(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            arguments = SimpleNamespace(tool="clang-tidy", build_dir=Path(directory))
            with mock.patch.object(static_analysis, "parse_arguments", return_value=arguments):
                self.assertEqual(static_analysis.main(), 2)

    def test_main_propagates_analyzer_failure_exit_code(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            build_directory = root / "Output/analysis"
            build_directory.mkdir(parents=True)
            source = root / "Src/Core/Bar.cpp"
            source.parent.mkdir(parents=True)
            source.touch()
            (build_directory / "compile_commands.json").write_text(
                json.dumps([{"directory": str(root), "file": str(source)}]),
                encoding="utf-8",
            )
            arguments = SimpleNamespace(tool="clang-tidy", build_dir=build_directory)
            completed = mock.Mock(returncode=17)

            with (
                mock.patch.object(static_analysis, "REPOSITORY_ROOT", root),
                mock.patch.object(static_analysis, "parse_arguments", return_value=arguments),
                mock.patch.object(static_analysis, "find_command", return_value="clang-tidy"),
                mock.patch.object(static_analysis.subprocess, "run", return_value=completed),
            ):
                self.assertEqual(static_analysis.main(), 17)

class PythonTestDependencyConfigurationTest(unittest.TestCase):
    def test_every_ctest_job_installs_datafetcher_dependencies_for_selected_python(self) -> None:
        coverage = WORKFLOW_TEXT.split("  coverage:", 1)[1].split("  sanitizers:", 1)[0]
        sanitizers = WORKFLOW_TEXT.split("  sanitizers:", 1)[1].split("  merge-gate:", 1)[0]
        for job in (coverage, sanitizers):
            with self.subTest(job=job[:40]):
                self.assertIn('python3 -m venv "$RUNNER_TEMP/datafetcher-test-venv"', job)
                self.assertIn("--requirement DataFetcher/requirements.txt", job)
                self.assertIn("BTE_REQUIRE_DATAFETCHER_TEST_DEPENDENCIES", job)
        quality_step = coverage.split("- name: Install coverage tools", 1)[1].split(
            "- name: Install pinned DataFetcher test dependencies", 1
        )[0]
        self.assertNotIn("DataFetcher/requirements.txt", quality_step)
        self.assertIn('BTE_QUALITY_PYTHON: ${{ runner.temp }}/quality-venv/bin/python', coverage)
        self.assertIn(
            'BTE_DATAFETCHER_TEST_PYTHON: ${{ runner.temp }}/datafetcher-test-venv/bin/python',
            coverage,
        )
        self.assertIn('-DPython3_EXECUTABLE="$RUNNER_TEMP/datafetcher-test-venv/bin/python"', sanitizers)

    def test_local_quality_installs_datafetcher_requirements_into_isolated_test_python(self) -> None:
        coverage_block = RUN_QUALITY_TEXT.split('local datafetcher_environment=', 1)[0]
        self.assertNotIn('DataFetcher/requirements.txt', coverage_block)
        self.assertIn('local datafetcher_environment="Output/DataFetcherTestVenv"', RUN_QUALITY_TEXT)
        self.assertIn('DataFetcher/requirements.txt', RUN_QUALITY_TEXT)
        self.assertIn(
            'coverage_arguments+=("-DPython3_EXECUTABLE=$(command -v "$datafetcher_test_python")")',
            RUN_QUALITY_TEXT,
        )


class ChangedBranchCoverageTest(unittest.TestCase):
    def test_workflow_installs_html_report_dependency_at_an_exact_version(self) -> None:
        self.assertIn("jinja2==3.1.6", COVERAGE_REQUIREMENTS)
        self.assertIn("markupsafe==3.0.3", COVERAGE_REQUIREMENTS)
        self.assertIn("--decisions", RUN_QUALITY_TEXT)

    def test_workflow_renders_coverage_for_the_submitted_commit(self) -> None:
        coverage_job = WORKFLOW_TEXT.split("  coverage:", 1)[1].split(
            "  sanitizers:", 1
        )[0]

        self.assertIn("runs-on: macos-latest", coverage_job)
        self.assertIn("timeout-minutes: 60", coverage_job)
        self.assertIn(
            "actions/setup-python@ece7cb06caefa5fff74198d8649806c4678c61a1",
            coverage_job,
        )
        self.assertIn("python-version: '3.12'", coverage_job)
        self.assertIn("brew install llvm@18", coverage_job)
        self.assertIn("--download-artifacts", coverage_job)
        self.assertIn("--verify-artifacts", coverage_job)
        self.assertIn("RunQuality.sh --coverage-only", coverage_job)
        self.assertIn("CC: clang", coverage_job)
        self.assertIn("CXX: clang++", coverage_job)
        self.assertIn("Output/CoverageReport/coverage.xml", coverage_job)
        self.assertIn("Output/CoverageReport/summary.md", coverage_job)
        self.assertLess(
            coverage_job.index("--download-artifacts"),
            coverage_job.index("--verify-artifacts"),
        )
        self.assertLess(
            coverage_job.index("--verify-artifacts"),
            coverage_job.index("run: ./RunQuality.sh --coverage-only"),
        )

    def test_changed_lines_parse_added_ranges_and_single_lines(self) -> None:
        diff = """+++ b/Src/Foo.cpp
@@ -2,0 +3,2 @@
@@ -9 +11 @@
"""

        self.assertEqual(
            branch_coverage.changed_lines(diff),
            {"Src/Foo.cpp": {3, 4, 11}},
        )

    def test_changed_lines_ignore_deleted_files(self) -> None:
        diff = """+++ /dev/null
@@ -1,2 +0,0 @@
"""

        self.assertEqual(branch_coverage.changed_lines(diff), {})

    def test_branch_counts_include_only_source_decisions_on_changed_lines(self) -> None:
        report = {
            "files": [
                {
                    "file": "Src/Foo.cpp",
                    "lines": [
                        {
                            "line_number": 3,
                            "gcovr/decision": {
                                "type": "conditional",
                                "count_true": 1,
                                "count_false": 0,
                            },
                        },
                        {
                            "line_number": 8,
                            "gcovr/decision": {"type": "switch", "count": 0},
                        },
                    ],
                }
            ]
        }

        self.assertEqual(
            branch_coverage.branch_counts(report, {"Src/Foo.cpp": {3}}),
            (1, 2),
        )

    def test_uncheckable_source_decisions_do_not_inflate_the_denominator(self) -> None:
        report = {
            "files": [
                {
                    "file": "Src/Foo.cpp",
                    "lines": [
                        {
                            "line_number": 3,
                            "gcovr/decision": {"type": "uncheckable"},
                        }
                    ],
                }
            ]
        }

        self.assertEqual(
            branch_coverage.branch_counts(report, {"Src/Foo.cpp": {3}}),
            (0, 0),
        )

    def test_no_changed_branches_has_an_empty_denominator(self) -> None:
        covered, total = branch_coverage.branch_counts({"files": []}, {})

        self.assertEqual((covered, total), (0, 0))
        self.assertEqual(branch_coverage.coverage_percentage(covered, total), 100.0)
        self.assertTrue(branch_coverage.meets_threshold(covered, total, 80.0))

    def test_changed_source_missing_from_report_is_rejected(self) -> None:
        self.assertEqual(
            branch_coverage.missing_changed_sources(
                {"files": []}, {"Src/New.cpp": {1, 2, 3}}
            ),
            ["Src/New.cpp"],
        )

    def test_changed_header_missing_from_report_has_no_branch_denominator(self) -> None:
        self.assertEqual(
            branch_coverage.missing_changed_sources(
                {"files": []}, {"Src/NewHeader.h": {1, 2, 3}}
            ),
            [],
        )

    def test_changed_branch_percentage_exposes_below_threshold_result(self) -> None:
        self.assertEqual(branch_coverage.coverage_percentage(3, 4), 75.0)
        self.assertFalse(branch_coverage.meets_threshold(3, 4, 80.0))

    def test_changed_branch_percentage_accepts_exact_threshold(self) -> None:
        self.assertEqual(branch_coverage.coverage_percentage(4, 5), 80.0)
        self.assertTrue(branch_coverage.meets_threshold(4, 5, 80.0))

    @mock.patch.object(branch_coverage, "parse_arguments")
    def test_main_propagates_git_failure(self, parse_arguments: mock.Mock) -> None:
        parse_arguments.return_value = Namespace(
            report=Path("coverage.json"),
            base="missing-base",
            head="head",
            fail_under=80.0,
        )
        with mock.patch.object(
            branch_coverage.subprocess,
            "run",
            side_effect=subprocess.CalledProcessError(128, ["git", "diff"]),
        ):
            with self.assertRaises(subprocess.CalledProcessError):
                branch_coverage.main()

    def run_main_with_counts(self, counts: list[int], threshold: float = 80.0) -> int:
        with tempfile.TemporaryDirectory() as directory:
            report = Path(directory) / "coverage.json"
            report.write_text(
                json.dumps(
                    {
                        "files": [
                            {
                                "file": "Src/Foo.cpp",
                                "lines": [
                                    {
                                        "line_number": 3 + index,
                                        "gcovr/decision": {
                                            "type": "switch",
                                            "count": count,
                                        },
                                    }
                                    for index, count in enumerate(counts)
                                ],
                            }
                        ]
                    }
                ),
                encoding="utf-8",
            )
            arguments = SimpleNamespace(
                report=report,
                base="base",
                head="head",
                fail_under=threshold,
            )
            diff_result = mock.Mock(
                stdout=f"+++ b/Src/Foo.cpp\n@@ -2,0 +3,{len(counts)} @@\n"
            )
            with (
                mock.patch.object(branch_coverage, "parse_arguments", return_value=arguments),
                mock.patch.object(branch_coverage.subprocess, "run", return_value=diff_result),
            ):
                return branch_coverage.main()

    def test_main_rejects_branch_coverage_below_threshold(self) -> None:
        self.assertEqual(self.run_main_with_counts([1, 1, 1, 0]), 1)

    def test_main_accepts_branch_coverage_at_exact_threshold(self) -> None:
        self.assertEqual(self.run_main_with_counts([1, 1, 1, 1, 0]), 0)

    def test_main_rejects_changed_source_missing_from_report(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            report = Path(directory) / "coverage.json"
            report.write_text('{"files": []}', encoding="utf-8")
            arguments = SimpleNamespace(
                report=report, base="base", head="head", fail_under=80.0
            )
            diff_result = mock.Mock(
                stdout="+++ b/Src/New.cpp\n@@ -0,0 +1,2 @@\n"
            )
            with (
                mock.patch.object(
                    branch_coverage, "parse_arguments", return_value=arguments
                ),
                mock.patch.object(
                    branch_coverage.subprocess, "run", return_value=diff_result
                ),
            ):
                self.assertEqual(branch_coverage.main(), 2)


if __name__ == "__main__":
    unittest.main()
