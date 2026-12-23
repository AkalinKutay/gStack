"""Rules of .github/workflows/ci.yml that would otherwise fail only on the runner, or not at all."""

import ast
import json
import re
import sys
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[3]
WORKFLOW = (REPO / ".github/workflows/ci.yml").read_text(encoding="utf-8")
PYTHON_PACKAGES = {"numpy": "python3-numpy", "yaml": "python3-yaml"}


def test_scripts():
    """Python files ctest runs: tests and the generators whose output they compare."""
    for path in (REPO / "tests").rglob("*.py"):
        reference = path.parent.parent.name == "reference"
        if reference or re.search(r"^test_|_test\.py$|^generate\.py$", path.name):
            yield path


class Workflow(unittest.TestCase):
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
                                      WORKFLOW, path)


if __name__ == "__main__":
    unittest.main()
