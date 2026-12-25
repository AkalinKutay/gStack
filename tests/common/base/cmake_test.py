"""Configures a small tree with the root CMake files: one violation per rule, and the flags."""

import json
import platform
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[3]

# A valid tree; each case below replaces or adds files.
TREE = {
    "src/common/util/CMakeLists.txt": "gstack_add_module(gstack_common)\n",
    "src/common/util/util.cpp": "int util();\nint util() { return 1; }\n",
    "src/radio/api/CMakeLists.txt": "gstack_add_module(gstack_radio_api DEPS gstack_common)\n",
    "src/radio/file/file.cpp": "int file();\nint file() { return 1; }\n",
    "src/radio/file/CMakeLists.txt": "gstack_add_module(gstack_radio_file DEPS gstack_radio_api)\n",
    "src/phy/CMakeLists.txt": "gstack_add_module(gstack_phy DEPS gstack_common)\n"
                              "gstack_add_kernels(gstack_phy k_scalar.cpp k_avx2.cpp k_vnni.cpp\n"
                              "                   k_neon.cpp k_armce.cpp)\n"
                              "gstack_add_subdirectories()\n",
    "src/phy/phy.cpp": "int phy();\nint phy() { return 1; }\n",
    **{f"src/phy/k_{s}.cpp": f"int k_{s}();\nint k_{s}() {{ return 1; }}\n"
       for s in ("scalar", "avx2", "vnni", "neon", "armce")},
    "src/phy/api/CMakeLists.txt": "add_library(gstack_phy_api INTERFACE)\n"
                                  "target_link_libraries(gstack_phy_api INTERFACE gstack_common)\n",
    "src/ran/CMakeLists.txt": "gstack_add_module(gstack_ran_mac DEPS gstack_phy_api)\n",
    "src/gnb/CMakeLists.txt": "gstack_add_module(gstack_gnb_app\n"
                              "  DEPS gstack_phy gstack_phy_api gstack_ran_mac gstack_radio_file)\n",
    "tests/phy/CMakeLists.txt": "gstack_add_test(phy_test DEPS gstack_phy)\n"
                                "gstack_add_kernels(phy_test t_avx2.cpp)\n",
    "tests/phy/phy_test.cpp": "#include <gtest/gtest.h>\nTEST(A, B) {}\n",
    "tests/phy/t_avx2.cpp": "#include <gtest/gtest.h>\nTEST(A, C) {}\n",
    # Targets that some presets do not have, with kernels: alone, and next to a test.
    "tests/bench/phy/CMakeLists.txt": "gstack_add_bench(phy_bench DEPS gstack_phy)\n"
                                      "gstack_add_kernels(phy_bench b_avx2.cpp b_neon.cpp)\n",
    "tests/fuzz/phy/CMakeLists.txt": "gstack_add_fuzz(phy_fuzz DEPS gstack_phy)\n"
                                     "gstack_add_kernels(phy_fuzz f_avx2.cpp f_neon.cpp)\n",
    "tests/mixed/CMakeLists.txt": "gstack_add_test(mixed_test SOURCES mixed_test.cpp)\n"
                                  "gstack_add_bench(mixed_bench)\n"
                                  "gstack_add_kernels(mixed_bench mb_avx2.cpp mb_neon.cpp)\n"
                                  "gstack_add_fuzz(mixed_fuzz)\n"
                                  "gstack_add_kernels(mixed_fuzz mf_avx2.cpp mf_neon.cpp)\n",
    **{f"tests/{name}.cpp": "\n" for name in (
        "bench/phy/phy_bench", "bench/phy/b_avx2", "bench/phy/b_neon",
        "fuzz/phy/phy_fuzz", "fuzz/phy/f_avx2", "fuzz/phy/f_neon",
        "mixed/mixed_test", "mixed/mixed_bench", "mixed/mixed_fuzz",
        "mixed/mb_avx2", "mixed/mb_neon", "mixed/mf_avx2", "mixed/mf_neon")},
    # Neither uses gstack_options.
    "tests/plain/CMakeLists.txt": "add_library(plain_library SHARED library.cpp)\n"
                                  "add_executable(plain_program program.cpp)\n"
                                  "target_link_libraries(plain_program PRIVATE plain_library)\n",
    "tests/plain/library.cpp": "int library();\nint library() { return 0; }\n",
    "tests/plain/program.cpp": "int library();\nint main() { return library(); }\n",
}


def phy(*lines):
    return {"src/phy/CMakeLists.txt": TREE["src/phy/CMakeLists.txt"] + "\n".join(lines) + "\n"}


NO_RADIO = "gstack_phy (src/phy) must not link gstack_radio_"
VIOLATIONS = [
    (phy("target_link_libraries(gstack_phy PUBLIC gstack_radio_api)"), NO_RADIO + "api"),
    (phy("target_link_libraries(gstack_phy PRIVATE gstack_radio_api)"), NO_RADIO + "api"),
    (phy("target_link_libraries(gstack_phy INTERFACE gstack_radio_api)"), NO_RADIO + "api"),
    (phy("target_link_libraries(gstack_phy PRIVATE $<BUILD_INTERFACE:gstack_radio_api>)"),
     NO_RADIO + "api"),
    (phy("target_link_libraries(gstack_phy PRIVATE $<$<CONFIG:Debug>:gstack_radio_api>)"),
     NO_RADIO + "api"),
    (phy("target_sources(gstack_phy PRIVATE $<TARGET_OBJECTS:gstack_radio_file>)"),
     NO_RADIO + "file"),
    (phy("target_sources(gstack_phy PRIVATE ../radio/file/file.cpp)"),
     "gstack_phy (src/phy) must not compile src/radio/file/file.cpp"),
    (phy("target_sources(gstack_phy INTERFACE ${PROJECT_SOURCE_DIR}/src/radio/file/file.cpp)"),
     "gstack_phy (src/phy) must not compile src/radio/file/file.cpp"),
    ({"src/common/util/CMakeLists.txt": "gstack_add_module(gstack_common DEPS gstack_phy)\n"},
     "gstack_common (src/common/arch) must not link gstack_phy"),
    ({"src/ran/CMakeLists.txt": "gstack_add_module(gstack_ran_mac DEPS gstack_phy)\n"},
     "gstack_ran_mac (src/ran) must not link gstack_phy (src/phy)"),
    ({"src/core/CMakeLists.txt": "gstack_add_module(gstack_core_amf DEPS gstack_ran_mac)\n"},
     "gstack_core_amf (src/core) must not link gstack_ran_mac"),
    ({"src/radio/api/CMakeLists.txt": "gstack_add_module(gstack_radio_api DEPS gstack_radio_file)\n"},
     "cyclic dependencies are not allowed"),
    (phy("gstack_add_kernels(gstack_phy k_sse9.cpp)"), "suffix is not one of"),
    (phy("gstack_add_kernels(gstack_phy missing_avx2.cpp)"), "missing_avx2.cpp does not exist"),
    ({"tests/phy/lost_scalar.cpp": "\n"}, "lost_scalar.cpp is not built"),
    ({"tests/phy/lost_neon.cpp": "\n", "tests/phy/CMakeLists.txt":
      TREE["tests/phy/CMakeLists.txt"].replace("DEPS", "SOURCES phy_test.cpp DEPS")},
     "lost_neon.cpp is not built"),
    ({"tests/bench/phy/lost_avx2.cpp": "\n"}, "lost_avx2.cpp is not built"),
    ({"tests/fuzz/phy/lost_avx2.cpp": "\n"}, "lost_avx2.cpp is not built"),  # dev has no fuzz targets
    ({"tests/phy/CMakeLists.txt":
      TREE["tests/phy/CMakeLists.txt"].replace("DEPS", "SOURCES missing.cpp DEPS")}, "missing.cpp"),
    ({"tests/phy/CMakeLists.txt": TREE["tests/phy/CMakeLists.txt"].replace("DEPS", "SHARDS 2 DEPS")},
     "phy_test: SHARDS 2 for 1 tests"),
    ({"tests/phy/CMakeLists.txt": TREE["tests/phy/CMakeLists.txt"].replace("DEPS", "SHARDS 0 DEPS")},
     "SHARDS 0 is not a number of shards"),
]


class CMake(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.directory = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.directory.cleanup)
        cls.root = Path(cls.directory.name) / "tree"
        cls.root.mkdir()
        shutil.copytree(REPO / "cmake", cls.root / "cmake")
        for name in ("CMakeLists.txt", "CMakePresets.json", "src/CMakeLists.txt", "tests/CMakeLists.txt"):
            (cls.root / name).parent.mkdir(exist_ok=True)
            shutil.copy(REPO / name, cls.root / name)
        for part in ("types.h", "arch", "simd"):
            source, target = REPO / "src/common" / part, cls.root / "src/common" / part
            target.parent.mkdir(parents=True, exist_ok=True)
            (shutil.copytree if source.is_dir() else shutil.copy)(source, target)
        cls.write(TREE)

    @classmethod
    def write(cls, files):
        for name, content in files.items():
            path = cls.root / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(content, encoding="utf-8")

    def configure(self, *options, preset="dev"):
        build = self.root / ("build" if preset == "dev" else f"build-{preset}")
        run = subprocess.run(["cmake", "--preset", preset, "-B", build,
                              "-DGSTACK_ENABLE_UHD=OFF", "-DGSTACK_ENABLE_ZMQ=OFF", "-DGSTACK_ONLY=",
                              *options], cwd=self.root, capture_output=True, text=True)
        # CMake wraps long messages.
        return run.returncode, " ".join((run.stdout + run.stderr).split())

    def configure_with(self, files, *options):
        self.write(files)
        try:
            return self.configure(*options)
        finally:
            for name in files:
                (self.root / name).unlink()
            self.write({name: TREE[name] for name in files if name in TREE})

    def test_violations_stop_the_configuration(self):
        for files, expected in VIOLATIONS:
            with self.subTest(files=files):
                status, output = self.configure_with(files)
                self.assertNotEqual(status, 0, output)
                self.assertIn(expected, output)

    def test_valid_tree(self):
        status, output = self.configure()
        self.assertEqual(status, 0, output)
        self.assertNotIn("Warning", output)
        # Only a warning in a module: its author is still writing.
        status, output = self.configure_with({"src/phy/new_avx2.cpp": "\n"})
        self.assertEqual(status, 0, output)
        self.assertIn("new_avx2.cpp is not built", output)

    def test_kernels_of_benchmarks_and_fuzz_targets(self):
        """Each preset builds the kernels of the targets it has and accepts those it lacks."""
        native = "avx2" if platform.machine() == "x86_64" else "neon"
        presets = [("dev", "g++", native, {"b", "mb"}), ("fuzz", "clang++-14", native,
                                                        {"b", "f", "mb", "mf"}),
                   ("aarch64-cross", "aarch64-linux-gnu-g++", "neon", set())]
        for preset, compiler, suffix, expected in presets:
            with self.subTest(preset=preset):
                if not shutil.which(compiler):
                    self.skipTest(f"no {compiler}")
                status, output = self.configure(preset=preset)
                self.assertEqual(status, 0, output)
                build = self.root / ("build" if preset == "dev" else f"build-{preset}")
                commands = json.loads((build / "compile_commands.json").read_text(encoding="utf-8"))
                built = {Path(c["file"]).stem for c in commands if "/tests/" in c["file"]}
                kernels = {name for name in built if name.rpartition("_")[0] in ("b", "f", "mb", "mf")}
                self.assertEqual(kernels, {f"{name}_{suffix}" for name in expected})

    def test_shards(self):
        """Every test runs in one shard for each SIMD value, and a shard without a test fails."""
        tests = ("#include <gtest/gtest.h>\nclass P : public testing::TestWithParam<int> {};\n"
                 "TEST_P(P, A) {}\nINSTANTIATE_TEST_SUITE_P(X, P, testing::Values(1, 2));\n")
        for shards, status in ((2, 0), (3, 8)):
            with self.subTest(shards=shards):
                self.write({"tests/sharded/sharded_test.cpp": tests, "tests/sharded/CMakeLists.txt":
                            f"gstack_add_test(sharded_test SIMD SHARDS {shards} TIMEOUT 77)\n"})
                try:
                    configured, output = self.configure()
                    self.assertEqual(configured, 0, output)
                    build = self.root / "build"
                    subprocess.run(["cmake", "--build", build, "--target", "sharded_test"], check=True,
                                   capture_output=True)
                    run = subprocess.run(["ctest", "-R", "^sharded_test", "-V"], cwd=build,
                                         capture_output=True, text=True)
                finally:
                    shutil.rmtree(self.root / "tests/sharded")
                self.assertEqual(run.returncode, status, run.stdout)
                for mode in ("scalar", "native", "auto"):
                    for shard in range(shards):
                        self.assertRegex(run.stdout, rf"sharded_test\.{mode}\.{shard} \.+ *"
                                         + (r"\*\*\*Failed" if shard == 2 else "Passed"))
                self.assertEqual(run.stdout.count("[       OK ] X/P.A/0"), 3)
                self.assertEqual(run.stdout.count("[       OK ] X/P.A/1"), 3)
                self.assertIn("Test timeout computed to be: 77", run.stdout)

    def test_every_target_binds_its_functions_at_the_start(self):
        for preset, compiler in (("dev", "g++"), ("fuzz", "clang++-14"),
                                 ("aarch64-cross", "aarch64-linux-gnu-g++")):
            with self.subTest(preset=preset):
                if not shutil.which(compiler):
                    self.skipTest(f"no {compiler}")
                # Cross builds link static programs, which have nothing to bind.
                status, output = self.configure("-DCMAKE_EXE_LINKER_FLAGS=", preset=preset)
                self.assertEqual(status, 0, output)
                build = self.root / ("build" if preset == "dev" else f"build-{preset}")
                subprocess.run(["cmake", "--build", build, "--target", "plain_program"], check=True,
                               capture_output=True)
                for file in ("plain_program", "libplain_library.so"):
                    text = subprocess.run(["readelf", "-W", "-l", "-d", build / "tests/plain" / file],
                                          check=True, capture_output=True, text=True).stdout
                    self.assertRegex(text, r"\(FLAGS\)\s+BIND_NOW", file)
                    self.assertIn("GNU_RELRO", text, file)

    def test_only_leaves_a_broken_module_out(self):
        broken = {"src/ran/CMakeLists.txt": "gstack_no_such_function()\n"}
        self.assertNotEqual(self.configure_with(broken)[0], 0)
        self.assertEqual(self.configure_with(broken, "-DGSTACK_ONLY=phy;radio/api")[0], 0)

    def test_flags(self):
        self.assertEqual(self.configure()[0], 0)
        commands = json.loads((self.root / "build/compile_commands.json").read_text(encoding="utf-8"))
        flags = {Path(c["file"]).name: c["command"].split() for c in commands}
        x86 = platform.machine() == "x86_64"
        base = (["-march=x86-64-v3", "-mtune=alderlake"] if x86
                else ["-march=armv8.2-a", "-mtune=cortex-a78ae"])
        # platform.md 6.1, 6.2
        common = base + """-std=c++20 -O2 -g -fno-math-errno -Werror -Wall -Wextra -Wpedantic -Wshadow
            -Wconversion -Wsign-conversion -Wold-style-cast -Wuseless-cast -Wduplicated-cond
            -Wlogical-op -Wnull-dereference -Wdouble-promotion -Wformat=2""".split()
        kernels = ({"k_scalar.cpp": [], "k_avx2.cpp": [], "k_vnni.cpp": ["-mavxvnni"]} if x86 else
                   {"k_scalar.cpp": [], "k_neon.cpp": [], "k_armce.cpp": ["-march=armv8.2-a+crypto"]})
        for file, extra in {"phy.cpp": None, "phy_test.cpp": None, **kernels}.items():
            with self.subTest(file=file):
                self.assertLessEqual(set(common), set(flags[file]))
                self.assertEqual("-ffp-contract=fast" in flags[file], extra is not None)
                machine = [f for f in flags[file] if f.startswith("-m")]
                self.assertEqual(machine, base + (extra or []))
        self.assertEqual({name for name in flags if name.startswith("k_")}, set(kernels))

    def test_warning_stops_the_build(self):
        warning = "int narrow(unsigned x);\nint narrow(unsigned x) { return x; }\n"
        self.write({"src/phy/narrow.cpp": warning})
        try:
            self.assertEqual(self.configure()[0], 0)
            run = subprocess.run(["cmake", "--build", self.root / "build", "--target", "gstack_phy", "-j2"],
                                 capture_output=True, text=True)
        finally:
            (self.root / "src/phy/narrow.cpp").unlink()
        self.assertNotEqual(run.returncode, 0)
        self.assertIn("-Werror=sign-conversion", run.stdout)


if __name__ == "__main__":
    unittest.main()
