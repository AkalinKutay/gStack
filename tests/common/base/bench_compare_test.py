"""scripts/test/bench_compare.py against hand-made Google Benchmark output."""

import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

SCRIPT = Path(__file__).resolve().parents[3] / "scripts/test/bench_compare.py"


def runs(name, times, unit="ns"):
    result = [{"name": name, "run_type": "iteration", "real_time": t, "time_unit": unit} for t in times]
    return result + [{"name": name + "_mean", "run_type": "aggregate", "real_time": 0, "time_unit": unit}]


class BenchCompare(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.root = Path(self.directory.name)

    def tearDown(self):
        self.directory.cleanup()

    def run_script(self, benchmarks, *options):
        file = self.root / "run.json"
        file.write_text(json.dumps({"benchmarks": benchmarks}), encoding="utf-8")
        return subprocess.run([sys.executable, SCRIPT, "--machine", "m", "--dir", self.root, *options, file],
                              capture_output=True, text=True)

    def test_median_against_limit(self):
        # The outliers would move the mean, not the median.
        self.assertEqual(self.run_script(runs("a", [100, 90, 5000]) + runs("b", [2, 2, 2], "us"),
                                         "--record").returncode, 0)
        self.assertEqual(self.run_script(runs("a", [105, 1, 9000])).returncode, 0)
        slow = self.run_script(runs("a", [106, 106, 106]) + runs("b", [1900]))
        self.assertEqual(slow.returncode, 1)
        self.assertIn("a: 100.0 -> 106.0 ns, +6.0 %  FAILED", slow.stdout)
        self.assertIn("b: 2000.0 -> 1900.0 ns, -5.0 %\n", slow.stdout)
        self.assertEqual(len(list((self.root / "results").glob("m-*.json"))), 1)

    def test_new_benchmark_passes_and_record_keeps_others(self):
        self.run_script(runs("a", [10]), "--record")
        new = self.run_script(runs("c", [7]))
        self.assertEqual((new.returncode, new.stdout),
                         (0, "c: 7.0 ns, no baseline\na: in the baseline but not in the results\n"))
        self.run_script(runs("c", [7]), "--record")
        baseline = json.loads((self.root / "baseline/m.json").read_text(encoding="utf-8"))
        self.assertEqual(baseline["median_ns"], {"a": 10.0, "c": 7.0})

    def test_empty_input_fails(self):
        self.assertNotEqual(self.run_script([]).returncode, 0)


if __name__ == "__main__":
    unittest.main()
