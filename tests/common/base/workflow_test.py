"""Rules of .github/workflows/ci.yml that would otherwise fail only on the runner, or not at all."""

import ast
import json
import os
import re
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

import yaml

REPO = Path(__file__).resolve().parents[3]
WORKFLOW = (REPO / ".github/workflows/ci.yml").read_text(encoding="utf-8")
PACKAGES = re.search(r"^  APT_PACKAGES: >-\n((?:    .*\n)+)", WORKFLOW, re.M).group(1).split()
PYTHON_PACKAGES = {"numpy": "python3-numpy", "yaml": "python3-yaml"}
# What find_program() of src/ asks for, where the package has another name.
PROGRAM_PACKAGES = {"autoreconf": "autoconf"}
# Programs that a script below scripts/host calls and its test does not replace.
HOST_PROGRAM_PACKAGES = {"grub-script-check": "grub-common"}

# Stands for sudo in load_sctp.sh. modprobe finds the module if $MODULE is "there", or "extra" and
# the package was installed.
SUDO = """#!/bin/bash
echo "$*" >> "$LOG"
case $1 in
  modprobe) [[ $MODULE == there || ( $MODULE == extra && -e $LOG.installed ) ]] ;;
  apt-get) [[ $MODULE != "no package" ]] && touch "$LOG.installed" ;;
esac
"""


def variables(node):
    """Names of every env: of the workflow, of a job or of a step."""
    if isinstance(node, dict):
        for key, value in node.items():
            yield from value if key == "env" else variables(value)
    elif isinstance(node, list):
        for value in node:
            yield from variables(value)


def test_scripts():
    """Python files ctest runs: tests and the generators whose output they compare."""
    for path in (REPO / "tests").rglob("*.py"):
        reference = path.parent.parent.name == "reference"
        if reference or re.search(r"^test_|_test\.py$|^generate\.py$", path.name):
            yield path


def jobs():
    """Name and text of every job."""
    parts = re.split(r"^  ([\w-]+):\n", WORKFLOW.split("\njobs:\n")[1], flags=re.M)
    return dict(zip(parts[1::2], parts[2::2]))


class Workflow(unittest.TestCase):
    def test_every_job_has_a_time_limit(self):
        self.assertGreaterEqual(len(jobs()), 5)
        for name, text in jobs().items():
            self.assertRegex(text, r"(?m)^    timeout-minutes: \d+$", name)

    def test_builds_restore_the_asn1_downloads(self):
        # The cache holds what this script downloads, and nothing the generator makes of it.
        self.assertEqual(set(re.findall(r"hashFiles\(([^)]*)\)", WORKFLOW)),
                         {"'scripts/fetch_asn1.py'"})
        self.assertTrue((REPO / "scripts/fetch_asn1.py").is_file())  # else the hash is empty
        for name, text in jobs().items():
            if "cmake --build" in text:
                self.assertRegex(text, r"uses: actions/cache@[^\n]*\n\s*with:\n"
                                 r"\s*path: build/cache/asn1\n\s*key: asn1-\$\{\{ hashFiles", name)
                self.assertLess(text.index("actions/cache@"), text.index("cmake --build"), name)

    def test_user_namespaces_are_allowed_where_tests_need_them(self):
        for name, text in jobs().items():
            if "ctest" in text and "runs-on: ubuntu-22.04\n" not in text:
                setting = "sysctl -w kernel.apparmor_restrict_unprivileged_userns=0"
                self.assertIn(setting, text, name)
                self.assertLess(text.index(setting), text.index("ctest"), name)

    def test_every_part_of_clang_tidy_runs(self):
        text = jobs()["tidy"]
        parts = [int(part) for part in re.search(r"part: \[([^\]]*)\]", text).group(1).split(",")]
        self.assertEqual(parts, list(range(1, len(parts) + 1)))
        self.assertIn("tidy.sh --part ${{ matrix.part }}/${{ strategy.job-total }}\n", text)
        self.assertNotRegex(text, r"exclude:|include:|continue-on-error|\n +(?:- )?if:")

    def test_variables_do_not_reach_the_tools(self):
        # make, configure and cmake read INSTALL, CC, CFLAGS, LDFLAGS, MAKEFLAGS, DESTDIR, V and more.
        names = list(variables(yaml.safe_load(WORKFLOW)))
        self.assertIn("APT_INSTALL", names)
        for name in names:
            self.assertRegex(name, r"^(APT|GSTACK)_[A-Z]+$")
        self.assertEqual(list(variables({"jobs": {"a": {"env": {"CC": 1}, "steps": [{"env": {"V": 1}}]}}})),
                         ["CC", "V"])
        self.assertNotRegex(WORKFLOW, r"GITHUB_ENV|\bexport\b")

    def test_sctp_is_loaded_before_the_tests(self):
        for name, text in jobs().items():
            if "ctest" in text:
                self.assertIn("run: scripts/dev/load_sctp.sh\n", text, name)
                self.assertLess(text.index("apt-get update"), text.index("load_sctp.sh"), name)
                self.assertLess(text.index("load_sctp.sh"), text.index("ctest"), name)

    def test_loading_sctp(self):
        kernel = os.uname().release
        load, install = "modprobe sctp", ("apt-get install -y --no-install-recommends "
                                          f"linux-modules-extra-{kernel}")
        for module, status, commands in (("there", 0, [load]), ("extra", 0, [load, install, load]),
                                         ("no package", 1, [load, install]),
                                         ("nowhere", 1, [load, install, load])):
            with self.subTest(module=module), tempfile.TemporaryDirectory() as directory:
                sudo, log = Path(directory) / "sudo", Path(directory) / "log"
                sudo.write_text(SUDO, encoding="utf-8")
                sudo.chmod(0o755)
                run = subprocess.run(
                    [REPO / "scripts/dev/load_sctp.sh"], capture_output=True, text=True,
                    env={"PATH": f"{directory}:{os.environ['PATH']}", "LOG": str(log), "MODULE": module})
                self.assertEqual(run.returncode, status)
                self.assertEqual(log.read_text(encoding="utf-8").splitlines(), commands)
                message = f"::error::no SCTP module for kernel {kernel}"
                self.assertEqual(run.stdout.startswith(message), status != 0, run.stdout)

    def test_actions_are_pinned_to_commits(self):
        uses = re.findall(r"uses:\s*(.*)", WORKFLOW)
        self.assertTrue(uses)
        for action in uses:
            self.assertRegex(action, r"^[\w-]+/[\w-]+@[0-9a-f]{40}  # v\d+\.\d+\.\d+$")

    def test_packages_come_from_ubuntu_without_recommended_ones(self):
        self.assertNotIn("add-apt-repository", WORKFLOW)
        self.assertNotIn("ppa:", WORKFLOW)
        installs = re.findall(r"apt-get install.*", WORKFLOW)
        self.assertTrue(installs)
        for install in installs:
            self.assertIn("--no-install-recommends", install)

    def test_presets_exist(self):
        presets = json.loads((REPO / "CMakePresets.json").read_text(encoding="utf-8"))
        names = {p["name"] for p in presets["configurePresets"]}
        used = set(re.findall(r"--preset ([a-z][\w-]*)", WORKFLOW))
        for matrix in re.findall(r"preset: \[([^\]]*)\]", WORKFLOW):
            used.update(matrix.split(", "))
        self.assertLessEqual({"dev", "release", "asan", "tsan", "coverage", "fuzz"}, used)
        self.assertLessEqual(used, names)

    def test_python_modules_are_installed(self):
        own = {p.stem for p in REPO.glob("tests/**/*.py")} | {p.name for p in REPO.glob("tests/**/")}
        for path in test_scripts():
            for node in ast.parse(path.read_text(encoding="utf-8")).body:
                if isinstance(node, ast.Import):
                    modules = [alias.name for alias in node.names]
                elif isinstance(node, ast.ImportFrom) and node.level == 0:
                    modules = [node.module]
                else:
                    continue
                for module in {name.split(".")[0] for name in modules} - own:
                    if module not in sys.stdlib_module_names:
                        self.assertIn(PYTHON_PACKAGES.get(module, f"a package for {module}"),
                                      PACKAGES, path)

    def test_python_modules_of_the_host_scripts_are_installed(self):
        # Their tests run them, and a shell script holds its Python as text.
        for path in (REPO / "scripts/host").glob("*.sh"):
            for module in re.findall(r"^(?:import|from) (\w+)", path.read_text(encoding="utf-8"), re.M):
                if module not in sys.stdlib_module_names:
                    self.assertIn(PYTHON_PACKAGES.get(module, f"a package for {module}"),
                                  PACKAGES, path)

    def test_programs_the_asn1_build_needs_are_installed(self):
        text = (REPO / "src/common/asn1/CMakeLists.txt").read_text(encoding="utf-8")
        programs = re.search(r"foreach\(tool ([^)]*)\)", text).group(1).split()
        self.assertIn("patch", programs)
        for program in programs:
            self.assertIn(PROGRAM_PACKAGES.get(program, program), PACKAGES)

    def test_programs_of_the_host_scripts_are_installed(self):
        texts = [p.read_text(encoding="utf-8") for p in (REPO / "scripts/host").rglob("*") if p.is_file()]
        for program, package in HOST_PROGRAM_PACKAGES.items():
            if any(program in text for text in texts):
                self.assertIn(package, PACKAGES, program)

    def test_builds_show_every_error(self):
        # One target is built only for the next step, which needs it.
        builds = [line for line in re.findall(r"run: (cmake --build .*)", WORKFLOW)
                  if "--target" not in line]
        self.assertTrue(builds)
        for build in builds:
            self.assertRegex(build, r" -- -k 0$")


if __name__ == "__main__":
    unittest.main()
