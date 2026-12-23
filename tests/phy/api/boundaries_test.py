#!/usr/bin/env python3
"""The module boundaries of src/phy/CMakeLists.txt (phy.md 7), and who may link the PHY."""

import argparse
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[3]
OPTIONS = argparse.Namespace(cmake="cmake", compiler="c++")

# file below src/phy, header it includes, whether phy.md 7 allows it
INCLUDES = [
    ("api/extra.h", "common/types.h", True),
    ("api/extra.h", "phy/common/limits.h", False),
    ("common/extra.h", "phy/api/messages.h", False),
    ("sequences/gold.h", "phy/common/limits.h", True),
    ("sequences/gold.h", "phy/api/messages.h", False),
    ("crc/crc.cpp", "phy/sequences/gold.h", False),
    ("modulation/mapper.cpp", "phy/ldpc/row_set.h", False),
    ("ofdm/plan.cpp", "phy/api/l1.h", False),
    ("ldpc/encoder.cpp", "phy/crc/crc.h", True),
    ("ldpc/encoder.cpp", "../api/messages.h", False),
    ("ldpc/cpu/ldpc_dec.h", "phy/ldpc/ul_plan.h", True),
    ("polar/encoder.cpp", "phy/ldpc/row_set.h", False),
    ("downlink/pdsch.cpp", "phy/ldpc/encoder.h", True),
    ("downlink/pdsch.cpp", "phy/uplink/pusch.h", False),
    ("uplink/pusch.cpp", "phy/ldpc/row_set.h", True),
    ("uplink/pusch.cpp", "phy/ldpc/cpu/ldpc_dec.h", False),
    ("uplink/pusch.cpp", "phy/processor/queues.h", False),
    ("processor/cpu_l1.cpp", "phy/ldpc/cpu/ldpc_dec.h", True),
    ("processor/cpu_l1.cpp", "phy/cuda/cuda_l1.h", False),
    ("cuda/descriptors.h", "phy/common/cb_crc.h", True),
    ("cuda/descriptors.h", "phy/ldpc/decoder.h", False),
    ("cuda/cuda_l1.cpp", "phy/ldpc/row_set.h", True),
    ("cuda/cuda_l1.cpp", "phy/ldpc/tables/bg1.h", True),
    ("cuda/cuda_l1.cpp", "phy/polar/tables/reliability.h", True),
    ("cuda/cuda_l1.cpp", "phy/ldpc/encoder.h", False),
    ("cuda/cuda_l1.cpp", "phy/polar/encoder.h", False),
    ("cuda/cuda_l1.cpp", "phy/processor/queues.h", False),
    ("l1_factory.cpp", "phy/processor/queues.h", True),
    ("l1_factory.cpp", "phy/cuda/cuda_l1.h", True),
]

# What a file may contain in front of the forbidden include without hiding it.
PRECEDING = ['#include "gold.h"  // [0, n)\n', "// a;b ]\n", "int x[4];\n"]

INTERFACE_TARGET = "add_library({name} INTERFACE)\ntarget_link_libraries({name} INTERFACE {link})\n"


def configure(files, only="phy"):
    with tempfile.TemporaryDirectory() as directory:
        root = Path(directory) / "repo"
        for part in ("CMakeLists.txt", "src/CMakeLists.txt", "src/phy/CMakeLists.txt",
                     "src/phy/api/CMakeLists.txt"):
            (root / part).parent.mkdir(parents=True, exist_ok=True)
            shutil.copy(REPO / part, root / part)
        for part in ("cmake", "src/common/arch", "src/common/simd"):
            shutil.copytree(REPO / part, root / part)
        for name, content in files.items():
            path = root / "src" / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(content, encoding="utf-8")
        run = subprocess.run(
            [OPTIONS.cmake, "-S", root, "-B", root / "build", "-G", "Ninja",
             f"-DCMAKE_CXX_COMPILER={OPTIONS.compiler}", "-DGSTACK_BUILD_TESTS=OFF",
             "-DGSTACK_ENABLE_UHD=OFF", "-DGSTACK_ENABLE_ZMQ=OFF", f"-DGSTACK_ONLY={only}"],
            capture_output=True, text=True)
        return run.returncode, run.stdout + run.stderr


def sources(allowed):
    files = {}
    for name, include, ok in INCLUDES:
        if ok or not allowed:
            line = f'#include "{include}"\n'
            files[f"phy/{name}"] = files.get(f"phy/{name}", "") + line
    return files


class Boundaries(unittest.TestCase):
    def test_every_violation_is_found(self):
        # A relative name is only recognized if the file is there, as by the compiler.
        status, output = configure(sources(allowed=False) | {"phy/extra/extra.cpp": "",
                                                             "phy/api/messages.h": ""})
        self.assertNotEqual(status, 0, output)
        expected = [f"src/phy/{name}: must not include {include}"
                    for name, include, ok in INCLUDES if not ok]
        expected.append("src/phy/extra: not a module")
        for finding in expected:
            self.assertIn(finding, output)
        findings = [line for line in output.splitlines()
                    if "must not include" in line or "not a module" in line]
        self.assertEqual(len(findings), len(expected), output)

    def test_other_text_hides_no_violation(self):
        line = '#include "phy/api/messages.h"\n'
        status, output = configure({f"phy/sequences/file{i}.cpp": text + line
                                    for i, text in enumerate(PRECEDING)})
        self.assertNotEqual(status, 0, output)
        for i in range(len(PRECEDING)):
            self.assertIn(f"src/phy/sequences/file{i}.cpp: must not include", output)

    def test_allowed_includes_pass(self):
        status, output = configure(sources(allowed=True))
        self.assertEqual(status, 0, output)

    def test_other_layers_link_the_interface_only(self):
        for layer, target, allowed in (("ran", "gstack_phy_api", True),
                                       ("ran", "gstack_phy", False),
                                       ("gnb", "gstack_phy", True),
                                       ("radio", "gstack_phy_api", False)):
            with self.subTest(layer=layer, target=target):
                text = INTERFACE_TARGET.format(name=f"gstack_{layer}_x", link=target)
                status, output = configure({f"{layer}/x/CMakeLists.txt": text},
                                           only=f"phy;{layer}")
                self.assertEqual(status == 0, allowed, output)
                if not allowed:
                    self.assertIn(f"must not link {target}", output)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--cmake", default=OPTIONS.cmake)
    parser.add_argument("--compiler", default=OPTIONS.compiler)
    OPTIONS, rest = parser.parse_known_args()
    unittest.main(argv=[sys.argv[0], *rest])
