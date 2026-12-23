#!/usr/bin/env python3
"""The link check of src/core/CMakeLists.txt: one violation per rule, and the allowed counterpart.

The same lists hold for #include, which scripts/dev/check_arch.py checks.
"""

import argparse
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[3]
OPTIONS = argparse.Namespace(cmake="cmake", compiler="c++")


def module(name, *deps):
    return f"gstack_add_module(gstack_core_{name} DEPS gstack_core_api {' '.join(deps)})\n"


# file, content, expected finding
VIOLATIONS = [
    ("smf/CMakeLists.txt", module("smf", "gstack_core_amf"),
     "gstack_core_smf (src/core/smf) must not link gstack_core_amf"),
    ("pcf/CMakeLists.txt", module("pcf", "gstack_core_dia"),  # dia is not configured
     "gstack_core_pcf (src/core/pcf) must not link gstack_core_dia"),
    ("udm/store/CMakeLists.txt", module("udm", "gstack_core_ausf"),
     "gstack_core_udm (src/core/udm) must not link gstack_core_ausf"),
    # A second target of a module, found by its directory and by its name.
    ("amf/ngap/CMakeLists.txt", module("amf_ngap"), None),
    ("upf/CMakeLists.txt", module("upf", "gstack_core_amf_ngap", "gstack_core_smf_session"),
     "gstack_core_upf (src/core/upf) must not link gstack_core_amf_ngap"),
    ("upf/CMakeLists.txt", None,
     "gstack_core_upf (src/core/upf) must not link gstack_core_smf_session"),
    ("billing/CMakeLists.txt", module("billing"), "src/core/billing: not a module"),
]

ALLOWED = [
    ("amf/CMakeLists.txt",
     module("amf", *(f"gstack_core_{m}" for m in ("ausf", "smf", "udm", "nas", "security")))
     + "add_subdirectory(ngap)\n"),
    ("amf/ngap/CMakeLists.txt", module("amf_ngap", "gstack_core_amf")),
    ("nas/CMakeLists.txt", module("nas")),
    ("app/CMakeLists.txt", module("app", "gstack_core_amf_ngap", "gstack_core_dia")),
]


def configure(files):
    with tempfile.TemporaryDirectory() as directory:
        root = Path(directory) / "repo"
        for part in ("CMakeLists.txt", "src/CMakeLists.txt"):
            (root / part).parent.mkdir(parents=True, exist_ok=True)
            shutil.copy(REPO / part, root / part)
        for part in ("cmake", "src/common/arch", "src/common/simd", "src/common/crypto"):
            shutil.copytree(REPO / part, root / part)
        (root / "src/core").mkdir()
        shutil.copy(REPO / "src/core/CMakeLists.txt", root / "src/core/CMakeLists.txt")
        for name, content in files:
            path = root / "src/core" / name
            path.parent.mkdir(parents=True, exist_ok=True)
            if content is not None:
                path.write_text(content, encoding="utf-8")
        run = subprocess.run(
            [OPTIONS.cmake, "-S", root, "-B", root / "build", "-G", "Ninja",
             f"-DCMAKE_CXX_COMPILER={OPTIONS.compiler}", "-DGSTACK_BUILD_TESTS=OFF",
             "-DGSTACK_ENABLE_UHD=OFF", "-DGSTACK_ENABLE_ZMQ=OFF", "-DGSTACK_ONLY=core",
             "-DGSTACK_ENABLE_CUDA=OFF"],
            capture_output=True, text=True)
        return run.returncode, run.stdout + run.stderr


class Boundaries(unittest.TestCase):
    def test_every_violation_is_found(self):
        status, output = configure([(name, content) for name, content, _ in VIOLATIONS])
        self.assertNotEqual(status, 0, output)
        expected = [finding for _, _, finding in VIOLATIONS if finding]
        for finding in expected:
            self.assertIn(finding, output)
        findings = [line for line in output.splitlines()
                    if "must not" in line or "not a module" in line]
        self.assertEqual(len(findings), len(expected), output)

    def test_allowed_dependencies_pass(self):
        status, output = configure(ALLOWED)
        self.assertEqual(status, 0, output)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--cmake", default=OPTIONS.cmake)
    parser.add_argument("--compiler", default=OPTIONS.compiler)
    OPTIONS, rest = parser.parse_known_args()
    unittest.main(argv=[sys.argv[0], *rest])
