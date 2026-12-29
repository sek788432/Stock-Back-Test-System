from __future__ import annotations

import os
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[3]


@unittest.skipUnless(os.name == "posix", "RunTest.sh is the Unix developer entry point")
class RunTestScriptTest(unittest.TestCase):
    def runScript(self, *arguments: str) -> str:
        with tempfile.TemporaryDirectory(prefix="bte-run-test-") as temporary:
            directory = Path(temporary)
            log = directory / "calls.txt"
            for name in ("cmake", "ctest"):
                script = directory / name
                script.write_text('#!/bin/sh\nprintf "%s\\n" "$*" >> "$BTE_TEST_CALL_LOG"\n', encoding="utf-8")
                script.chmod(0o755)
            environment = dict(os.environ, PATH=str(directory) + os.pathsep + os.environ["PATH"],
                               BTE_TEST_CALL_LOG=str(log))
            subprocess.run([str(ROOT / "RunTest.sh"), *arguments], env=environment,
                           check=True, capture_output=True, text=True)
            return log.read_text(encoding="utf-8")

    def test_runtime_profile_is_explicit_for_default_and_bundled_runs(self) -> None:
        self.assertIn("-DBTE_BUNDLE_MANAGED_PYTHON_RUNTIME=OFF", self.runScript())
        self.assertIn("-DBTE_BUNDLE_MANAGED_PYTHON_RUNTIME=ON", self.runScript("--managed-runtime"))

    def test_test_build_does_not_modify_launch_app_bundle(self) -> None:
        for arguments in ((), ("--managed-runtime",)):
            with self.subTest(arguments=arguments):
                calls = self.runScript(*arguments).splitlines()
                test_build = ROOT / "Output" / "qt-test"
                self.assertIn(f"-B {test_build}", calls[0])
                self.assertEqual(calls[1], f"--build {test_build} --parallel")
                self.assertEqual(calls[2], f"--test-dir {test_build} --output-on-failure --no-tests=error")
