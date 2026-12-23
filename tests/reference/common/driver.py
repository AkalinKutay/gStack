"""Command line shared by the generate.py scripts.

    generate.py            write the vector files of this directory to tests/vectors/<name>/
    generate.py --check    build them in memory and compare byte by byte with the stored files
    generate.py --out DIR  use DIR instead of tests/vectors/<name>/
"""

import argparse
import pathlib
import sys

VECTORS = pathlib.Path(__file__).resolve().parents[2] / "vectors"


def run(name, builders):
    """builders: {file name: function returning a vecfile.VectorFile}."""
    parser = argparse.ArgumentParser(description=f"Reference vectors: {name}")
    parser.add_argument("--check", action="store_true", help="compare with the stored files")
    parser.add_argument("--out", type=pathlib.Path, default=VECTORS / name)
    parser.add_argument("files", nargs="*", help="only these files")
    arguments = parser.parse_args()
    unknown = set(arguments.files) - set(builders)
    if unknown:
        parser.error(f"unknown file: {', '.join(sorted(unknown))}")

    failed = False
    for file_name, build in builders.items():
        if arguments.files and file_name not in arguments.files:
            continue
        data, path = build().tobytes(), arguments.out / file_name
        if arguments.check:
            same = path.is_file() and path.read_bytes() == data
            failed |= not same
            print(f"{name}/{file_name}: {'identical' if same else 'DIFFERS'}")
        else:
            arguments.out.mkdir(parents=True, exist_ok=True)
            path.write_bytes(data)
            print(f"{name}/{file_name}: {len(data)} bytes")
    if arguments.check and not arguments.files:
        stale = {p.name for p in arguments.out.glob("*.vec")} - set(builders)
        failed |= bool(stale)
        for file_name in sorted(stale):
            print(f"{name}/{file_name}: no builder produces this file")
    sys.exit(1 if failed else 0)
