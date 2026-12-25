#!/usr/bin/env python3
"""The module boundaries of src/ran/CMakeLists.txt (ran-protocols.md 12)."""

import argparse
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[3]
OPTIONS = argparse.Namespace(cmake="cmake", compiler="c++")

# file below src/ran, header it includes, whether ran-protocols.md 12 allows it
INCLUDES = [
    ("api/extra.h", "common/types.h", True),
    ("api/extra.h", "ran/api/types.h", True),
    ("api/extra.h", "ran/mac/pdu/pdu.h", False),
    ("api/extra.h", "common/crypto/cipher.h", False),
    ("mac/slot/loop.cpp", "ran/api/interfaces.h", True),
    ("mac/slot/loop.cpp", "ran/mac/pdu/pdu.h", True),
    ("mac/slot/loop.cpp", "phy/api/messages.h", True),
    ("mac/slot/loop.cpp", "ran/rlc/am.h", False),
    ("mac/slot/loop.cpp", "../../rlc/um.h", False),
    ("mac/slot/loop.cpp", "common/crypto/cipher.h", False),
    ("rlc/am.cpp", "am.h", True),
    ("rlc/am.cpp", "ran/pdcp/tx.h", False),
    ("rlc/am.cpp", "common/buffer/pool.h", True),
    ("pdcp/tx.cpp", "common/crypto/cipher.h", True),
    ("pdcp/tx.cpp", "common/asn1/asn1.h", False),
    ("pdcp/tx.cpp", "ran/sdap/sdap.h", False),
    ("sdap/sdap.cpp", "ran/gtpu/port.h", False),
    ("gtpu/port.cpp", "common/gtpu/gtpu.h", True),
    ("gtpu/port.cpp", "common/sctp/sctp.h", False),
    ("up/loop.cpp", "ran/pdcp/tx.h", False),
    ("up/loop.cpp", "ran/sdap/sdap.h", False),
    ("up/loop.cpp", "ran/gtpu/port.h", False),
    ("rrc/ue/machine.cpp", "common/asn1/asn1.h", True),
    ("rrc/ue/machine.cpp", "common/crypto/kdf/kdf.h", True),
    ("rrc/ue/machine.cpp", "ran/pdcp/srb.h", False),
    ("rrc/ue/machine.cpp", "ran/ngap/codec/codec.h", False),
    ("ngap/proc/setup.cpp", "common/sctp/transport.h", True),
    ("ngap/proc/setup.cpp", "common/crypto/cipher.h", True),
    ("ngap/proc/setup.cpp", "common/gtpu/gtpu.h", False),
    ("ngap/proc/setup.cpp", "ran/rrc/ue/machine.h", False),
]

# Ways to write a forbidden include that a search for lines misses; file below src/ran/mac
HIDDEN_INCLUDES = {
    "comment_before.cpp": '/**/ #include "ran/rlc/am.h"\n',
    "comment_inside.cpp": '#include /**/ "ran/rlc/am.h"\n',
    "comment_after_hash.cpp": '# /* a\n b */ include "ran/rlc/am.h"\n',
    "joined_lines.cpp": '#include \\\n"ran/rlc/am.h"\n',
    "joined_word.cpp": '#inc\\\nlude "ran/rlc/am.h"\n',
    "bracket.cpp": '#include "ran/api/types.h"  // [0, n)\n#include "ran/rlc/am.h"\n',
    "detour.cpp": '#include "ran/mac/../rlc/am.h"\n',
    # behind an include directory of its own: src/ran, src/ran/rlc, src/common, the repository
    "directory.cpp": '#include "rlc/am.h"\n',
    "directory_of_module.cpp": '#include <am.h>\n',
    "directory_of_library.cpp": '#include "crypto/cipher.h"\n',
    "directory_above.cpp": '#include "src/ran/rlc/am.h"\n',
}
NOT_LITERAL = {
    "macro.cpp": '#define H "ran/rlc/am.h"\n#include H\n',
    "next.cpp": '#include_next <ran/rlc/am.h>\n',
}
HARMLESS = {
    "comment.cpp": '// #include "ran/rlc/am.h"\n/*\n#include "ran/rlc/am.h"\n*/\n',
    "own.h": "",
    "own.cpp": '#include "own.h"  // "ran/rlc/am.h"\n#include <netinet/sctp.h>\n',
}
OTHER_MODULES = {"rlc/am.h": "", "rlc/am.cpp": ""}
SRC = "${PROJECT_SOURCE_DIR}/src"

# a module and what a part of it, or a library of a part, links; whether that is allowed
LINKS = [
    ("mac", "gstack_ran_api", True),
    ("pdcp", "gstack_crypto", True),
    ("ngap", "gstack_sctp", True),
    ("mac", "gstack_ran_rlc", False),
    ("rlc", "gstack_crypto", False),
    ("up", "gstack_ran_pdcp", False),
    ("rrc", "gstack_ran_pdcp_srb", False),
]
# what else a part of the MAC may try, and what is reported
HIDDEN_LINKS = [
    ("target_link_libraries({0} PUBLIC $<BUILD_INTERFACE:gstack_ran_rlc>)", "link gstack_ran_rlc"),
    ("target_link_libraries({0} PRIVATE $<$<CONFIG:Debug>:gstack_ran_rlc>)", "link gstack_ran_rlc"),
    ("target_link_libraries({0} INTERFACE gstack_ran_rlc)", "link gstack_ran_rlc"),
    ("add_library(other ALIAS gstack_ran_rlc)\ntarget_link_libraries({0} PUBLIC other)",
     "link other"),
    ("target_sources({0} PRIVATE $<TARGET_OBJECTS:gstack_ran_rlc>)", "link gstack_ran_rlc"),
    (f"target_sources({{0}} PRIVATE {SRC}/ran/rlc/am.cpp)", "compile src/ran/rlc/am.cpp"),
    (f"target_sources({{0}} INTERFACE {SRC}/ran/rlc/am.cpp)", "compile src/ran/rlc/am.cpp"),
    (f"target_sources({{0}} PRIVATE $<BUILD_INTERFACE:{SRC}/ran/rlc/am.cpp>)",
     "compile src/ran/rlc/am.cpp"),
    ("target_sources({0} PRIVATE ../../rlc/am.cpp)", "compile src/ran/rlc/am.cpp"),
    (f"target_sources({{0}} PRIVATE {SRC}/common/crypto/cipher.cpp)",
     "compile src/common/crypto/cipher.cpp"),
]

PART = "gstack_add_module(gstack_ran_{module}{part} DEPS {link})\n"


def configure(files, only="ran"):
    with tempfile.TemporaryDirectory() as directory:
        root = Path(directory) / "repo"
        for part in ("CMakeLists.txt", "src/CMakeLists.txt", "src/ran/CMakeLists.txt",
                     "src/phy/CMakeLists.txt", "src/phy/api/CMakeLists.txt"):
            (root / part).parent.mkdir(parents=True, exist_ok=True)
            shutil.copy(REPO / part, root / part)
        for part in ("cmake", "src/common/arch", "src/common/simd"):
            shutil.copytree(REPO / part, root / part)
        for name, content in files.items():
            path = root / "src/ran" / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(content, encoding="utf-8")
        run = subprocess.run(
            [OPTIONS.cmake, "-S", root, "-B", root / "build", "-G", "Ninja",
             f"-DCMAKE_CXX_COMPILER={OPTIONS.compiler}", "-DGSTACK_BUILD_TESTS=OFF",
             "-DGSTACK_ENABLE_UHD=OFF", "-DGSTACK_ENABLE_ZMQ=OFF", f"-DGSTACK_ONLY={only}"],
            capture_output=True, text=True)
        ninja = root / "build/build.ninja"
        return (run.returncode, run.stdout + run.stderr,
                ninja.read_text(encoding="utf-8") if ninja.is_file() else "")


def sources(allowed):
    files = {}
    for name, include, ok in INCLUDES:
        if ok or not allowed:
            files[name] = files.get(name, "") + f'#include "{include}"\n'
    return files


class Boundaries(unittest.TestCase):
    def test_every_violation_is_found(self):
        # A relative name is only recognized if the file is there, as by the compiler.
        status, output, _ = configure(sources(allowed=False) | {"rlc/um.h": "", "rlc/am.h": "",
                                                                "extra/extra.cpp": ""})
        self.assertNotEqual(status, 0, output)
        expected = [f"src/ran/{name}: must not include {include}"
                    for name, include, ok in INCLUDES if not ok]
        expected.append("src/ran/extra: not a module")
        for finding in expected:
            self.assertIn(finding, output)
        findings = [line for line in output.splitlines()
                    if "must not include" in line or "not a module" in line]
        self.assertEqual(len(findings), len(expected), output)

    def test_allowed_includes_pass(self):
        status, output, _ = configure(sources(allowed=True) | {"rlc/am.h": ""})
        self.assertEqual(status, 0, output)

    def assert_findings(self, output, expected):
        findings = {line.strip() for line in output.splitlines()
                    if " must not " in line or "only #include" in line}
        self.assertEqual(findings, set(expected), output)

    def test_hidden_includes_are_found(self):
        files = {f"mac/{name}": text
                 for name, text in (HIDDEN_INCLUDES | NOT_LITERAL | HARMLESS).items()}
        files["../common/crypto/cipher.h"] = ""
        status, output, _ = configure(files | OTHER_MODULES)
        self.assertNotEqual(status, 0, output)
        expected = []
        for name, text in HIDDEN_INCLUDES.items():
            include = re.findall(r'["<]([^"<>]+)[">]', text)[-1]
            expected.append(f"src/ran/mac/{name}: must not include {include}")
        expected += ["src/ran/mac/macro.cpp: #include H: only #include with a literal name",
                     "src/ran/mac/next.cpp: #include_next <ran/rlc/am.h>: only #include with a "
                     "literal name"]
        self.assert_findings(output, expected)

    def test_links_follow_the_same_table(self):
        for allowed in (True, False):
            files, expected = {}, []
            for number, (module, link, _) in enumerate(
                    item for item in LINKS if item[2] == allowed):
                for part in ("", "_part"):
                    files[f"{module}/part{number}{part}/CMakeLists.txt"] = PART.format(
                        module=module, part=part, link=link)
                    expected.append(f"gstack_ran_{module}{part} must not link {link}")
            with self.subTest(allowed=allowed):
                status, output, _ = configure(files)
                self.assertEqual(status == 0, allowed, output)
                self.assert_findings(output, [] if allowed else expected)

    def test_hidden_links_are_found(self):
        # In one run: a violation is reported and the run goes on to the end of src/ran.
        files, expected = {}, []
        for number, (line, finding) in enumerate(HIDDEN_LINKS):
            target = f"gstack_ran_mac_part{number}"
            text = PART.format(module="mac", part=f"_part{number}", link="gstack_ran_api")
            text += line.replace("{0}", target)
            files[f"mac/part{number}/CMakeLists.txt"] = text
            expected.append(f"{target} must not {finding}")
        # A name of its own does not hide a target.
        files["mac/named/CMakeLists.txt"] = (
            "add_library(unusual INTERFACE)\n"
            "target_link_libraries(unusual INTERFACE gstack_ran_rlc)\n")
        expected.append("unusual must not link gstack_ran_rlc")
        files["rlc/named/CMakeLists.txt"] = "add_library(plain INTERFACE)\n"
        files["mac/plain/CMakeLists.txt"] = PART.format(module="mac", part="_plain", link="plain")
        expected.append("gstack_ran_mac_plain must not link plain")
        files["../common/crypto/cipher.cpp"] = ""
        status, output, _ = configure(files | OTHER_MODULES)
        self.assertNotEqual(status, 0, output)
        self.assert_findings(output, expected)

    def test_a_module_collects_its_parts_and_respects_the_selection(self):
        files = {
            "mac/pdu/pdu.cpp": "",
            "mac/dci/dci.cpp": "",
            "mac/tables/scale_scalar.cpp": "",
            "pdcp/tx.cpp": "",
            "pdcp/rohc/CMakeLists.txt": PART.format(module="pdcp", part="", link="gstack_ran_api"),
            "pdcp/rohc/adapter.cpp": "",
        }
        status, output, ninja = configure(files)
        self.assertEqual(status, 0, output)
        for name in files:
            if name.endswith(".cpp"):
                objects = [line for line in ninja.splitlines()
                           if line.startswith("build ") and f"{name}.o:" in line]
                self.assertEqual(len(objects), 1, f"{name}: {objects}")
        self.assertNotIn("is not built", output)

        status, output, ninja = configure(files, only="ran/mac/pdu")
        self.assertEqual(status, 0, output)
        self.assertIn("mac/pdu/pdu.cpp.o:", ninja)
        for name in ("mac/dci/dci.cpp", "mac/tables/scale_scalar.cpp", "pdcp/tx.cpp",
                     "pdcp/rohc/adapter.cpp"):
            self.assertNotIn(f"{name}.o:", ninja)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--cmake", default=OPTIONS.cmake)
    parser.add_argument("--compiler", default=OPTIONS.compiler)
    OPTIONS, rest = parser.parse_known_args()
    unittest.main(argv=[sys.argv[0], *rest])
