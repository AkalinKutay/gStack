#!/usr/bin/env python3
"""trace2perfetto.py <trace.bin> [-o <out.json>]

Converts a dump of common/trace (layout: src/common/trace/dump_file.h) to the JSON trace event
format, which https://ui.perfetto.dev and chrome://tracing open. Default output: <trace.bin>.json
"""

import argparse
import json
import struct
import sys

MAGIC = b"GSTRACE1"
HEADER = struct.Struct("<qqIII")  # trigger time, Unix offset, process id, names, threads
EVENT = struct.Struct("<qIIHH")  # time, slot, arg, name, phase
BEGIN, END, INSTANT = 0, 1, 2
SLOTS_PER_FRAME, FRAMES = 20, 1024


class FormatError(Exception):
    pass


class Reader:
    def __init__(self, data):
        self.data, self.at = data, 0

    def take(self, size):
        if size > len(self.data) - self.at:
            raise FormatError(f"the file ends early, at byte {len(self.data)}")
        self.at += size
        return self.data[self.at - size:self.at]

    def unpack(self, layout):
        return layout.unpack(self.take(layout.size))

    def text(self):
        (size,) = self.unpack(struct.Struct("<H"))
        return self.take(size).decode("utf-8", "replace")


def slot_name(index):
    """SFN and slot as in the log: 512.7"""
    return f"{index // SLOTS_PER_FRAME % FRAMES}.{index % SLOTS_PER_FRAME}"


def microseconds(ns):
    return ns / 1000


def thread_events(reader, names, pid, tid):
    (count,) = reader.unpack(struct.Struct("<Q"))
    depth = 0
    for time_ns, slot, arg, name, phase in EVENT.iter_unpack(reader.take(count * EVENT.size)):
        if name >= len(names) or phase > INSTANT:
            raise FormatError(f"thread {tid}: invalid event {name}, phase {phase}")
        event = {"name": names[name], "cat": "gstack", "ph": "BEi"[phase],
                 "ts": microseconds(time_ns), "pid": pid, "tid": tid}
        if phase == INSTANT:
            event["s"] = "t"
        elif phase == BEGIN:
            depth += 1
        elif depth == 0:
            continue  # its begin is older than the dump
        else:
            depth -= 1
        event["args"] = {"slot": slot_name(slot), "slot_index": slot, "arg": arg}
        yield event


def convert(data):
    reader = Reader(data)
    if reader.take(len(MAGIC)) != MAGIC:
        raise FormatError("not a gStack trace")
    trigger_ns, unix_offset_ns, pid, name_count, thread_count = reader.unpack(HEADER)
    reason = reader.text()
    names = [reader.text() for _ in range(name_count)]

    events = [{"name": "process_name", "ph": "M", "pid": pid, "tid": 0, "ts": 0,
               "args": {"name": "gStack"}}]
    for position in range(thread_count):
        (tid,) = reader.unpack(struct.Struct("<I"))
        for key, value in (("thread_name", {"name": reader.text()}),
                           ("thread_sort_index", {"sort_index": position})):
            events.append({"name": key, "ph": "M", "pid": pid, "tid": tid, "ts": 0, "args": value})
        events.extend(thread_events(reader, names, pid, tid))
    if reader.at != len(data):
        raise FormatError(f"{len(data) - reader.at} bytes too many")
    events.append({"name": f"trigger: {reason}", "cat": "gstack", "ph": "i", "s": "g",
                   "ts": microseconds(trigger_ns), "pid": pid, "tid": 0})
    return {"traceEvents": events, "displayTimeUnit": "ns",
            "otherData": {"reason": reason, "trigger_unix_ns": trigger_ns + unix_offset_ns}}


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("trace")
    parser.add_argument("-o", "--output", help="default: <trace>.json")
    args = parser.parse_args()
    try:
        with open(args.trace, "rb") as file:
            trace = convert(file.read())
        with open(args.output or args.trace + ".json", "w", encoding="utf-8") as file:
            json.dump(trace, file)
    except (OSError, FormatError) as error:
        sys.exit(f"trace2perfetto.py: {args.trace}: {error}")


if __name__ == "__main__":
    main()
