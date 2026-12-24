"""usage: trace2perfetto_test.py <command that writes a sample trace file to a directory>...

scripts/dev/trace2perfetto.py with files made by hand and with one of the real writer. SCHEMA and
check() follow the "Trace Event Format" document that perfetto.dev/docs/getting-started/other-formats
names as the specification of the format."""

import json
import struct
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path

SAMPLE = sys.argv[1:]
SCRIPT = Path(__file__).resolve().parents[3] / "scripts/dev/trace2perfetto.py"
NUMBER = (int, float)

# Phase -> field -> type; fields in OPTIONAL may be missing, others must not be there.
SCHEMA = {
    "B": {"name": str, "cat": str, "ts": NUMBER, "pid": int, "tid": int, "args": dict},
    "E": {"name": str, "cat": str, "ts": NUMBER, "pid": int, "tid": int, "args": dict},
    "i": {"name": str, "cat": str, "ts": NUMBER, "pid": int, "tid": int, "args": dict, "s": str},
    "M": {"name": str, "ts": NUMBER, "pid": int, "tid": int, "args": dict},
}
OPTIONAL = {"cat", "args", "s"}
METADATA = {"process_name": ("name", str), "thread_name": ("name", str),
            "thread_sort_index": ("sort_index", int)}


def check(test, trace):
    """Raises if Perfetto would drop or misplace something."""
    test.assertLessEqual({"traceEvents"}, trace.keys())
    test.assertIn(trace.get("displayTimeUnit", "ms"), ("ms", "ns"))
    open_names, last = {}, {}
    for event in trace["traceEvents"]:
        fields = SCHEMA[event["ph"]]
        test.assertLessEqual(event.keys() - {"ph"}, fields.keys(), event)
        test.assertLessEqual(fields.keys() - OPTIONAL, event.keys(), event)
        for field in event.keys() - {"ph"}:
            test.assertIsInstance(event[field], fields[field], event)
            test.assertNotIsInstance(event[field], bool)
        if event["ph"] == "M":
            key, kind = METADATA[event["name"]]
            test.assertIsInstance(event["args"][key], kind)
            continue
        thread = event["pid"], event["tid"]
        test.assertGreaterEqual(event["ts"], last.get(thread, 0), "time runs backwards")
        last[thread] = event["ts"]
        if event["ph"] == "i":
            test.assertIn(event.get("s", "t"), ("g", "p", "t"))
        elif event["ph"] == "B":
            open_names.setdefault(thread, []).append(event["name"])
        else:
            test.assertTrue(open_names.get(thread), "end without a begin")
            test.assertEqual(open_names[thread].pop(), event["name"], "blocks overlap")


def text(value):
    return struct.pack("<H", len(value)) + value


def event(time_ns, slot, arg, name, phase):
    return struct.pack("<qIIHH", time_ns, slot, arg, name, phase)


def thread(tid, name, *events):
    return struct.pack("<I", tid) + text(name) + struct.pack("<Q", len(events)) + b"".join(events)


def dump(names, *threads, trigger=9_000, reason=b"late", magic=b"GSTRACE1"):
    return (magic + struct.pack("<qqIII", trigger, 1_000_000, 77, len(names), len(threads)) +
            text(reason) + b"".join(map(text, names)) + b"".join(threads))


class Trace2Perfetto(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.root = Path(self.directory.name)

    def tearDown(self):
        self.directory.cleanup()

    def run_script(self, data, *options):
        self.file = self.root / "t.bin"
        self.file.write_bytes(data)
        return subprocess.run([sys.executable, SCRIPT, self.file, *options], capture_output=True,
                              text=True)

    def convert(self, data):
        result = self.run_script(data)
        self.assertEqual((result.returncode, result.stdout, result.stderr), (0, "", ""))
        trace = json.loads((self.root / "t.bin.json").read_text(encoding="utf-8"))
        check(self, trace)
        return trace

    def test_every_field(self):
        trace = self.convert(dump(
            [b"slot", b"late"],
            thread(5, b"ran-slot", event(1_234, 20 * 1024 + 47, 0, 0, 0), event(2_000, 0, 6, 1, 2),
                   event(2_001, 47, 1, 0, 1)),
            thread(6, b"l1-dl")))
        meta = {"ph": "M", "pid": 77, "ts": 0}
        both = {"cat": "gstack", "pid": 77}
        self.assertEqual(trace["traceEvents"], [
            {"name": "process_name", "tid": 0, "args": {"name": "gStack"}, **meta},
            {"name": "thread_name", "tid": 5, "args": {"name": "ran-slot"}, **meta},
            {"name": "thread_sort_index", "tid": 5, "args": {"sort_index": 0}, **meta},
            {"name": "slot", "ph": "B", "tid": 5, "ts": 1.234,
             "args": {"slot": "2.7", "slot_index": 20527, "arg": 0}, **both},
            {"name": "late", "ph": "i", "s": "t", "tid": 5, "ts": 2.0,
             "args": {"slot": "0.0", "slot_index": 0, "arg": 6}, **both},
            {"name": "slot", "ph": "E", "tid": 5, "ts": 2.001,
             "args": {"slot": "2.7", "slot_index": 47, "arg": 1}, **both},
            {"name": "thread_name", "tid": 6, "args": {"name": "l1-dl"}, **meta},
            {"name": "thread_sort_index", "tid": 6, "args": {"sort_index": 1}, **meta},
            {"name": "trigger: late", "ph": "i", "s": "g", "tid": 0, "ts": 9.0, **both},
        ])
        self.assertEqual(trace["otherData"], {"reason": "late", "trigger_unix_ns": 1_009_000})

    def test_blocks_cut_by_the_window(self):
        # Ends of "a" and "b" whose begins are too old, and a block that is still open.
        trace = self.convert(dump([b"a", b"b"], thread(
            5, b"t", event(1, 0, 0, 1, 1), event(2, 0, 0, 0, 0), event(3, 0, 0, 1, 0),
            event(4, 0, 0, 1, 1), event(5, 0, 0, 0, 1), event(6, 0, 0, 0, 1),
            event(7, 0, 0, 1, 0))))
        self.assertEqual([(e["ph"], e["name"], e["ts"]) for e in trace["traceEvents"]
                          if e["ph"] in "BE"],
                         [("B", "a", 0.002), ("B", "b", 0.003), ("E", "b", 0.004),
                          ("E", "a", 0.005), ("B", "b", 0.007)])

    def test_output_option(self):
        self.assertEqual(self.run_script(dump([]), "-o", self.root / "x").returncode, 0)
        check(self, json.loads((self.root / "x").read_text(encoding="utf-8")))
        self.assertFalse((self.root / "t.bin.json").exists())

    def test_damaged_files(self):
        whole = dump([b"a"], thread(5, b"t", event(1, 0, 0, 0, 2)))
        for size in range(len(whole)):
            result = self.run_script(whole[:size])
            self.assertEqual(result.returncode, 1, size)
            self.assertRegex(result.stderr, r"^trace2perfetto.py: .*t.bin: .*\n$")
        for data, message in ((dump([], magic=b"GSTRACE2"), "not a gStack trace"),
                              (whole + b"x", "1 bytes too many"),
                              (dump([b"a"], thread(5, b"t", event(1, 0, 0, 1, 2))), "invalid event"),
                              (dump([b"a"], thread(5, b"t", event(1, 0, 0, 0, 3))), "phase 3")):
            result = self.run_script(data)
            self.assertEqual(result.returncode, 1)
            self.assertIn(message, result.stderr)
        self.assertFalse((self.root / "t.bin.json").exists())

    def test_file_of_the_real_writer(self):
        before = time.time_ns()
        subprocess.run([*SAMPLE, self.root], check=True)
        after = time.time_ns()
        (file,) = self.root.glob("trace-*-sample_run.bin")
        trace = self.convert(file.read_bytes())
        self.assertEqual(trace["otherData"]["reason"], "sample run")
        self.assertTrue(before <= trace["otherData"]["trigger_unix_ns"] <= after)

        events = trace["traceEvents"]
        threads = {e["args"]["name"]: e["tid"] for e in events if e["name"] == "thread_name"}
        self.assertEqual(threads.keys(), {"ran-slot", "l1-dl"})
        blocks = [e for e in events if e["ph"] in "BE" and e["tid"] == threads["l1-dl"]]
        expected = []
        for slot in range(100):
            expected += [("B", "slot", slot, 0), ("B", "encode", slot, 2 * slot),
                         ("E", "encode", slot, 0), ("E", "slot", slot, 0)]
        expected.append(("B", "slot", 100, 0))
        self.assertEqual([(e["ph"], e["name"], e["args"]["slot_index"], e["args"]["arg"])
                          for e in blocks], expected)
        self.assertEqual([(e["ph"], e["name"], e["args"]["slot"], e["args"]["arg"])
                          for e in events if e["tid"] == threads["ran-slot"] and e["ph"] != "M"],
                         [("i", "late", "512.7", 2**32 - 1)])
        (trigger,) = [e for e in events if e["name"] == "trigger: sample run"]
        self.assertGreaterEqual(trigger["ts"], blocks[-1]["ts"])


if __name__ == "__main__":
    unittest.main(argv=sys.argv[:1])
