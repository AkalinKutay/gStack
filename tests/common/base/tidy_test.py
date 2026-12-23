"""Argument checks of scripts/dev/tidy.sh; clang-tidy itself does not run."""

import subprocess
import tempfile
import unittest
from pathlib import Path

SCRIPT = Path(__file__).resolve().parents[3] / "scripts/dev/tidy.sh"


def tidy(*args):
    run = subprocess.run([SCRIPT, *args], capture_output=True, text=True)
    return run.returncode, run.stderr


class Tidy(unittest.TestCase):
    def test_missing_path_and_build_fail(self):
        with tempfile.TemporaryDirectory() as build:
            status, error = tidy("-p", build, __file__)
            self.assertEqual(status, 2)
            self.assertIn("no compile_commands.json", error)
            (Path(build) / "compile_commands.json").write_text("[]", encoding="utf-8")
            status, error = tidy("-p", build, Path(__file__).parent, Path(build) / "typo")
            self.assertEqual(status, 2)
            self.assertIn("typo does not exist", error)


if __name__ == "__main__":
    unittest.main()
