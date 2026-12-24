#!/usr/bin/env python3
"""Compare the reference model with the test data and code tables of Sionna.

    compare_sionna.py --sionna DIR            compare; DIR is a Sionna source tree
    compare_sionna.py --sionna DIR --record   also write sionna_evidence.json

Without --sionna the tree is $GSTACK_PEERS_DIR/src/sionna, where scripts/test/peers/fetch_peers.sh
puts the pinned commit. Without both nothing is compared: the script says so and exits with 77,
which ctest reports as skipped. A tree that does not exist is a failure.

Only data files are read; Sionna itself is neither imported nor needed. sionna_evidence.json holds
the commit, the SHA-256 of the files and the number of equal items of the last recorded run. A later
run must read the same files and reach the same numbers. The digests of the code tables in it also
serve the unit tests, which run without Sionna.
"""

import argparse
import hashlib
import json
import os
import pathlib
import re
import subprocess
import sys

import numpy as np

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1]))

from coding import crc, ldpc, ldpc_rate_match, polar, segmentation, shared_channel
from common import stimulus
from downlink import pdsch
from sequences import reference_signals

URL = "https://github.com/NVlabs/sionna"
EVIDENCE = pathlib.Path(__file__).resolve().parent / "sionna_evidence.json"
SKIPPED = 77


def table_digest(rows):
    """SHA-256 of a table of integers, written as little-endian int32 row by row."""
    return hashlib.sha256(np.array(rows, dtype="<i4").tobytes()).hexdigest()


def recorded_digest(name):
    """table_digest() of a Sionna code table as stored in the evidence file."""
    return json.loads(EVIDENCE.read_text(encoding="utf-8"))["comparisons"][name]["table_sha256"]


def bits(array):
    return np.asarray(array).astype(np.uint8)


# --- Comparisons: each returns (files read, number of items, number of equal items, extra fields)


def compare_crc(tree):
    """One 10-bit word and its parity bits for every generator of TS 38.212 5.1."""
    files, equal = [], 0
    for name in crc.POLYNOMIALS:
        pair = [tree / f"test/codes/crc/{stem}_CRC{name}.npy" for stem in ("crc_u", "crc_x_ref_np")]
        word, parity = (bits(np.load(path)).reshape(-1) for path in pair)
        equal += np.array_equal(crc.parity(word, name), parity)
        files += pair
    return files, len(crc.POLYNOMIALS), equal, {}


def compare_polar(tree):
    """Uplink code words with CRC11: puncturing, shortening and repetition."""
    files, count, equal = [], 0, 0
    for coded_path in sorted((tree / "test/codes/polar").glob("E*_c.npy")):
        word_path = coded_path.with_name(coded_path.name.replace("_c.npy", "_u.npy"))
        words, coded = bits(np.load(word_path)), bits(np.load(coded_path))
        for word, expected in zip(words, coded, strict=True):
            c = crc.attach(word, "11")
            f = polar.encode(c, len(expected), polar.uci_parameters(len(c), len(expected))).f
            equal += np.array_equal(f, expected)
        count += len(words)
        files += [word_path, coded_path]
    return files, count, equal, {}


LDPC_WORDS = 10


def compare_ldpc_generators(tree):
    """Generator matrices k x n of the rate matched code (RV 0, no bit interleaver), stored as index
    pairs from 1. A matrix counts as equal if LDPC_WORDS random words give the same code word; a
    wrong one passes with probability 2^-LDPC_WORDS at most."""
    files, equal = sorted((tree / "test/codes/ldpc").glob("k*_n*_G.npy")), 0
    for path in files:
        k, n = map(int, re.fullmatch(r"k(\d+)_n(\d+)_G", path.stem).groups())
        rows, columns = np.load(path).astype(np.int64) - 1
        graph = segmentation.base_graph(k, k / n)
        plan = segmentation.plan(k, graph)
        same = True
        for i in range(LDPC_WORDS):
            word = stimulus.bits(f"sionna/{path.stem}/{i}", k)
            expected = np.bincount(columns, weights=word[rows], minlength=n).astype(np.int64) % 2
            d, null = ldpc.encode(graph, plan.z, word)
            sent = ldpc_rate_match.select_positions(null, len(d), 0, n)
            same &= np.array_equal(d[sent], expected)
        equal += same
    return files, len(files), equal, {}


def read_csv(path):
    return [line.split(";") for line in path.read_text(encoding="utf-8-sig").splitlines() if line]


def compare_base_graph(graph):
    def compare(tree):
        path = tree / f"src/sionna/phy/fec/ldpc/codes/5G_bg{graph}.csv"
        expected, row = [], None
        for cells in read_csv(path)[2:]:  # two header lines; the row index is given once per row
            row = int(cells[0]) if cells[0] else row
            expected.append([row, *map(int, cells[1:10])])
        table = [[row, column, *values] for row, column, values in ldpc.GRAPHS[graph][0]]
        equal = sum(a == b for a, b in zip(table, expected)) if len(table) == len(expected) else 0
        return [path], len(expected), equal, {"table_sha256": table_digest(expected)}
    return compare


def compare_polar_sequence(tree):
    path = tree / "src/sionna/phy/fec/polar/codes/polar_5G.csv"
    expected = [int(value) for _, value in sorted((int(i), q) for i, q in read_csv(path))]
    equal = sum(a == b for a, b in zip(polar.POLAR_SEQUENCE, expected, strict=True))
    return [path], len(expected), equal, {"table_sha256": table_digest(expected)}


def compare_transport_blocks(tree):
    """Transport block to g, and g to the scrambled bits of TS 38.211 6.3.1.1 (= 7.3.1.1, q = 0)."""
    files, equal = sorted((tree / "test/unit/nr/tb_refs").glob("*.npz")), 0
    for path in files:
        with np.load(path) as case:
            tb, scrambled, g = (bits(case[key][0]) for key in ("u_ref", "c_ref", "c_ref_no_scr"))
            rate, qm, layers, rnti, n_id = (case[key].item() for key in (
                "coderate", "num_bits_per_symbol", "num_layers", "n_rnti", "n_id"))
        output = shared_channel.encode(tb, rate, qm, layers, len(g), (0,))[3][0]
        equal += (np.array_equal(output, g)
                  and np.array_equal(pdsch.scrambled_bits(output, rnti, n_id), scrambled))
    return files, len(files), equal, {}


# Layout of reference_dmrs_*.npy, found by searching slot, symbol, identity and n_SCID for every
# column: column j belongs to slot DMRS_SLOTS[j // 5 % 4] and to an antenna port with the cover
# DMRS_COVERS[j % 5] = (w_f(1), w_t(1)); the rows are the four DM-RS symbols one after the other.
DMRS_SLOTS, DMRS_SYMBOLS, DMRS_N_ID = (0, 1, 5, 9), (2, 3, 10, 11), 4
DMRS_COVERS = ((1, 1), (-1, 1), (1, 1), (-1, -1), (-1, -1))


def compare_dmrs(tree):
    """DM-RS of double-symbol positions; an item is one column of one OFDM symbol."""
    files = [tree / f"test/unit/nr/reference_dmrs_{i}.npy" for i in (1, 2)]
    count, equal, largest = 0, 0, 0.0
    for path in files:
        data = np.load(path)
        length = len(data) // len(DMRS_SYMBOLS)
        for j, column in enumerate(data.T):
            w_f, w_t = DMRS_COVERS[j % 5]
            for i, symbol in enumerate(DMRS_SYMBOLS):
                c_init = reference_signals.shared_channel_init(DMRS_SLOTS[j // 5 % 4], symbol,
                                                               DMRS_N_ID, 0)
                r = reference_signals.sequence(c_init, length)
                r[1::2] *= w_f
                difference = np.abs(column[length * i:length * (i + 1)] - r * w_t ** (i % 2)).max()
                largest = max(largest, float(difference))
                equal += difference < 1e-5
                count += 1
    print(f"dmrs: largest difference {largest:.1e}")
    return files, count, int(equal), {"distinct_c_init": len(DMRS_SLOTS) * len(DMRS_SYMBOLS)}


COMPARISONS = {
    "crc": compare_crc,
    "polar_code_words": compare_polar,
    "polar_sequence": compare_polar_sequence,
    "base_graph_1": compare_base_graph(1),
    "base_graph_2": compare_base_graph(2),
    "ldpc_generators": compare_ldpc_generators,
    "transport_blocks": compare_transport_blocks,
    "dmrs": compare_dmrs,
}


def name_range(names):
    """The directory with the first and the last file name."""
    names = sorted(names)
    return names[0] if len(names) == 1 else f"{names[0]} .. {pathlib.PurePath(names[-1]).name}"


def run(tree):
    results = {}
    for name, compare in COMPARISONS.items():
        files, items, equal, extra = compare(tree)
        content = hashlib.sha256()
        for path in sorted(files):
            content.update(path.read_bytes())
        results[name] = {
            "files": name_range(path.relative_to(tree).as_posix() for path in files),
            "file_count": len(files), "sha256": content.hexdigest(), "items": items,
            "equal": int(equal), **extra}
        print(f"{name}: {int(equal)} of {items} equal ({len(files)} files)", flush=True)
    return results


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--sionna", type=pathlib.Path, help="Sionna source tree")
    parser.add_argument("--record", action="store_true", help="write sionna_evidence.json")
    arguments = parser.parse_args()
    tree = arguments.sionna
    if tree is None and os.environ.get("GSTACK_PEERS_DIR"):
        tree = pathlib.Path(os.environ["GSTACK_PEERS_DIR"], "src", "sionna")
    if tree is None:
        print("SKIPPED: neither --sionna DIR nor GSTACK_PEERS_DIR, nothing compared")
        return SKIPPED
    if not tree.is_dir():
        print(f"FAILED: no Sionna source tree {tree}")
        return 1

    results = run(tree)
    failed = [name for name, result in results.items()
              if result["equal"] != result["items"] or not result["items"]]
    if arguments.record and not failed:
        commit = subprocess.run(["git", "-C", str(tree), "rev-parse", "HEAD"], check=True,
                                capture_output=True, encoding="utf-8").stdout.strip()
        EVIDENCE.write_text(json.dumps({"source": URL, "commit": commit, "comparisons": results},
                                       indent=2) + "\n", encoding="utf-8")
    recorded = json.loads(EVIDENCE.read_text(encoding="utf-8"))["comparisons"]
    changed = [name for name in results.keys() | recorded.keys()
               if results.get(name) != recorded.get(name)]
    for name in failed:
        print(f"FAILED: {name} differs from the model")
    for name in sorted(changed):
        print(f"FAILED: {name} differs from {EVIDENCE.name}")
    return 1 if failed or changed else 0


if __name__ == "__main__":
    sys.exit(main())
