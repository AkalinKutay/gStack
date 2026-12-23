#!/usr/bin/env python3
"""Compares Google Benchmark results with the baseline of this machine (platform.md 7.2).

usage: bench_compare.py --machine NAME [--record] result.json...

Input: the JSON files gstack_add_bench tests write to <build dir>/bench/. The median time of the
repetitions is compared with tests/bench/baseline/<machine>.json; a benchmark slower than the limit
gives exit status 1. Benchmarks of the baseline that did not run are only listed. The medians are
stored in tests/bench/results/<machine>-<commit>.json.
--record writes the medians to the baseline instead of comparing.
"""

import argparse
import json
import statistics
import subprocess
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
NS = {"ns": 1.0, "us": 1e3, "ms": 1e6, "s": 1e9}


def read_medians(files):
    times = {}
    for file in files:
        for run in json.loads(Path(file).read_text(encoding="utf-8"))["benchmarks"]:
            if run.get("run_type") == "aggregate":
                continue
            if run.get("error_occurred"):
                raise SystemExit(f"{file}: {run['name']}: {run.get('error_message', 'failed')}")
            times.setdefault(run["name"], []).append(run["real_time"] * NS[run["time_unit"]])
    if not times:
        raise SystemExit("no benchmark results in the input")
    return {name: statistics.median(values) for name, values in times.items()}


def commit():
    def git(*args):
        return subprocess.run(["git", "-C", REPO, *args], capture_output=True, text=True)

    head = git("rev-parse", "--short=12", "HEAD")
    if head.returncode != 0:
        return "uncommitted"
    return head.stdout.strip() + ("-dirty" if git("status", "--porcelain").stdout else "")


def write(path, machine, medians):
    path.parent.mkdir(parents=True, exist_ok=True)
    content = {"machine": machine, "median_ns": dict(sorted(medians.items()))}
    path.write_text(json.dumps(content, indent=2) + "\n", encoding="utf-8")


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--machine", required=True, help="file name of the baseline, e.g. i7-1355u")
    parser.add_argument("--dir", type=Path, default=REPO / "tests/bench")
    parser.add_argument("--limit", type=float, default=5.0, help="allowed slowdown in percent")
    parser.add_argument("--record", action="store_true", help="update the baseline")
    parser.add_argument("results", nargs="+")
    args = parser.parse_args()

    medians = read_medians(args.results)
    baseline_file = args.dir / "baseline" / f"{args.machine}.json"
    baseline = {}
    if baseline_file.exists():
        baseline = json.loads(baseline_file.read_text(encoding="utf-8"))["median_ns"]
    if args.record:
        write(baseline_file, args.machine, {**baseline, **medians})
        return 0

    write(args.dir / "results" / f"{args.machine}-{commit()}.json", args.machine, medians)
    slower = 0
    for name, now in sorted(medians.items()):
        if name not in baseline:
            print(f"{name}: {now:.1f} ns, no baseline")
            continue
        change = 100.0 * (now / baseline[name] - 1.0)
        failed = now * 100.0 > baseline[name] * (100.0 + args.limit)
        slower += failed
        mark = "  FAILED" if failed else ""
        print(f"{name}: {baseline[name]:.1f} -> {now:.1f} ns, {change:+.1f} %{mark}")
    for name in sorted(baseline.keys() - medians.keys()):
        print(f"{name}: in the baseline but not in the results")
    return 1 if slower else 0


if __name__ == "__main__":
    sys.exit(main())
