"""Arguments and file selection of scripts/dev/tidy.sh; clang-tidy itself does not run."""

import json
import os
import subprocess
import tempfile
import unittest
from pathlib import Path

SCRIPT = Path(__file__).resolve().parents[3] / "scripts/dev/tidy.sh"

# Prints the files of the database that run-clang-tidy would check: those a pattern is found in.
RUN_CLANG_TIDY = """#!/usr/bin/env python3
import json, re, sys
arguments = sys.argv[1:]
patterns = [a for a in arguments if a.startswith("^")] or [".*"]
database = arguments[arguments.index("-p") + 1] + "/compile_commands.json"
for file in {c["file"] for c in json.load(open(database))}:
    if re.search("|".join(patterns), file):
        print(file)
"""


def tidy(*args, **options):
    run = subprocess.run([SCRIPT, *args], capture_output=True, text=True, **options)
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
            status, error = tidy("-p", build, Path(__file__).parent)
            self.assertNotEqual(status, 0)
            self.assertIn("compiles no file below the paths", error)
            for part in ("0/4", "5/4", "1", "1/0", "a/b", "1/4/2"):
                status, error = tidy("-p", build, "--part", part, Path(__file__).parent)
                self.assertEqual(status, 2, part)
                self.assertIn("is not <i>/<n>", error)

    def test_the_parts_hold_every_file_once(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory).resolve()
            for name in ("bin", "a", "a/b", "ab"):
                (root / name).mkdir()
            program = root / "bin/run-clang-tidy-14"
            program.write_text(RUN_CLANG_TIDY, encoding="utf-8")
            program.chmod(0o755)
            environment = {**os.environ, "PATH": f"{root / 'bin'}:{os.environ['PATH']}"}
            # Names that contain each other or are no plain pattern; ab/ is not below a/.
            wanted = [str(root / "a" / name) for name in
                      ("x.cpp", "xx.cpp", "b/x.cpp", "x.cpp.cpp", "c++(1).cpp", "x_cpp", "z.cpp")]
            files = [*wanted, *wanted[:2], str(root / "ab/x.cpp")]  # two targets compile the first two
            (root / "compile_commands.json").write_text(
                json.dumps([{"directory": str(root), "file": file} for file in files]), encoding="utf-8")
            for count in range(1, 10):
                found = []
                for index in range(1, count + 1):
                    run = subprocess.run([SCRIPT, "-p", root, "--part", f"{index}/{count}", root / "a"],
                                         check=True, capture_output=True, text=True, env=environment)
                    part = [line for line in run.stdout.splitlines() if line.startswith("/")]
                    self.assertLessEqual(len(part), -(-len(wanted) // count))
                    found += part
                self.assertEqual(sorted(found), sorted(wanted), count)


if __name__ == "__main__":
    unittest.main()
