#!/usr/bin/env python3
"""Block error rate of the reference decoders on the AWGN channel.

Usage: simulate.py [--jobs N] [--check] [configuration[@SNR] ...]

Writes bler_results.py, which generate.py turns into a vector file. A complete run takes hours of
processor time, so every point is stored as soon as it is done; test_decoders.py repeats two of the
short ones. --check repeats the named points and compares them with the stored counts.

Bits are sent as QPSK, one bit per axis. SNR is E_s/N_0 of the QPSK symbol, the same for every bit.
A block counts as decoded in the first iteration whose information bits all equal the sent ones,
which is where a decoder that stops on the CRC stops. Noise comes from decoders/channel.py, so a
point is reproducible up to the rounding of tanh in blocks that hardly converge.
"""

import argparse
import collections
import concurrent.futures
import fcntl
import itertools
import pathlib
import pprint
import runpy
import sys

import numpy as np

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1]))

from coding import ldpc, ldpc_rate_match, polar
from common import stimulus
from decoders import channel, ldpc_bp, polar_sc

RESULTS = pathlib.Path(__file__).resolve().parent / "bler_results.py"
MAX_ITERATIONS = 50
ENOUGH_ERRORS = 100

Ldpc = collections.namedtuple("Ldpc", "graph z filler e snr_db chunk blocks")
Polar = collections.namedtuple("Polar", "k e snr_db chunk blocks")

def steps(first, last):
    """first, first + 0.2 dB, .., last."""
    return tuple(tenths / 10 for tenths in range(round(10 * first), round(10 * last) + 1, 2))


# Code blocks of TS 38.104 V17.23.0 Annex A channels (K', Z, F and E per code block) and two of
# short transport blocks. The first SNRs cover the fall of the curve with 50 iterations, the others
# those with 8 down to 4: the scheduler may cut the decoder to 4 iterations (docs/phy.md 5.4).
LDPC = {
    "a9_4_rate_0p93": Ldpc(1, 384, 0, 9128, (6.7, 6.8, 6.9, 7.0, 7.1, *steps(7.3, 8.1)), 25, 1000),
    "a4_12": Ldpc(1, 320, 688, 9792, (2.4, 2.5, 2.6, 2.7, 2.8, *steps(3.1, 4.7)), 25, 1000),
    "a1_5": Ldpc(1, 208, 200, 14688, (-2.3, -2.2, -2.1, -2.0, *steps(-1.4, 0.4)), 25, 1000),
    "a3_12": Ldpc(2, 288, 72, 14688, (-4.6, -4.5, -4.4, -4.3, *steps(-3.6, -1.4)), 25, 1000),
    "tbs984_rate_0p46": Ldpc(2, 104, 40, 2200, (0.3, 0.5, 0.7, *steps(0.9, 3.1)), 100, 4000),
    "tbs96_rate_0p21": Ldpc(2, 20, 88, 528, (-3.5, -3.0, -2.5, -2.0, -1.5, -1.0, -0.5, 0.0), 500,
                            10000),
}

# UCI code blocks of TS 38.212 clause 6.3.1: K = A + 6 or A + 11.
POLAR = {
    "a12_e64": Polar(18, 64, (-2.0, -1.0, 0.0, 1.0, 2.0), 5000, 50000),
    "a19_e128": Polar(25, 128, (-3.0, -2.0, -1.0, 0.0), 5000, 50000),
    "a22_e288": Polar(33, 288, (-6.0, -5.0, -4.0, -3.0), 5000, 50000),
    "a40_e160": Polar(51, 160, (-1.0, 0.0, 1.0, 2.0), 5000, 50000),
    "a100_e512": Polar(111, 512, (-3.0, -2.5, -2.0, -1.5, -1.0), 2000, 20000),
    "a300_e1000": Polar(311, 1000, (-1.0, -0.5, 0.0, 0.5, 1.0), 2000, 20000),
}


def ldpc_blocks(name, snr_db, chunk):
    """(LLRs for the decoder, sent information and filler bits [columns][Z][1])."""
    c = LDPC[name]
    info = stimulus.bits(f"bler/{name}", ldpc.GRAPHS[c.graph][3] * c.z - c.filler)
    d, null = ldpc.encode(c.graph, c.z, info)
    f, _ = ldpc_rate_match.rate_match(d, null, c.graph, c.z, len(d), 0, c.e, 2)
    received = channel.llr(f, snr_db, f"bler/{name}/{snr_db}/{chunk}", c.chunk)
    buffer = channel.ldpc_buffer(null, c.graph, c.z, len(d), 2, [(0, received)])
    sent = np.concatenate([info, np.zeros(c.filler, dtype=np.uint8)]).reshape(-1, c.z, 1) == 1
    return channel.ldpc_codeword_llr(buffer, null, c.graph, c.z), sent


def information_bits(sent):
    """Acceptance test of ldpc_bp.decode: all information bits are right."""
    return lambda hard, _: (hard[:len(sent)] == sent).all(axis=(0, 1))


def ldpc_chunk(name, snr_db, chunk):
    """Blocks decoded in iteration 1 .. MAX_ITERATIONS."""
    c = LDPC[name]
    start, sent = ldpc_blocks(name, snr_db, chunk)
    result = ldpc_bp.decode(ldpc_bp.active_rows(c.graph, c.z, start), c.z, start, MAX_ITERATIONS,
                            information_bits(sent))
    return np.bincount(result.iterations, minlength=MAX_ITERATIONS + 1)[1:]


def polar_blocks(name, snr_db, chunk):
    """(LLRs of the rate matched bits, sent bits)."""
    c = POLAR[name]
    sent = stimulus.bits(f"bler/{name}", c.k)
    coded = polar.encode(sent, c.e, polar.uci_parameters(c.k, c.e)).f
    return channel.llr(coded, snr_db, f"bler/{name}/{snr_db}/{chunk}", c.chunk), sent


def polar_chunk(name, snr_db, chunk):
    """[blocks decoded without an error]."""
    c = POLAR[name]
    received, sent = polar_blocks(name, snr_db, chunk)
    decoded = polar_sc.decode(received, c.k, polar.uci_parameters(c.k, c.e)).c
    return np.array([(decoded == sent[:, None]).all(axis=0).sum()])


def point(name, snr_db, pool=None):
    """(blocks, counts of decoded blocks); stops after a batch of chunks with enough errors."""
    c, run = (LDPC[name], ldpc_chunk) if name in LDPC else (POLAR[name], polar_chunk)
    blocks, decoded = 0, 0
    chunks = iter(range(c.blocks // c.chunk))
    while blocks - np.sum(decoded) < ENOUGH_ERRORS:
        batch = list(itertools.islice(chunks, 4))  # fixed: independent of the number of processes
        if not batch:
            break
        for counts in (pool.map if pool else map)(run, *zip(*((name, snr_db, i) for i in batch))):
            decoded = decoded + counts
        blocks += c.chunk * len(batch)
    return blocks, [int(count) for count in decoded]


def selected(names):
    """[(configuration, SNR)] of the command line arguments; none: everything."""
    grid = {name: c.snr_db for name, c in (*LDPC.items(), *POLAR.items())}
    points = []
    for argument in names or grid:
        name, _, snr_db = argument.partition("@")
        if name not in grid or (snr_db and float(snr_db) not in grid[name]):
            sys.exit(f"unknown point {argument}")
        points += [(name, value) for value in grid[name] if not snr_db or value == float(snr_db)]
    return points


def store(results):
    """{(configuration, SNR): (blocks, counts)} as one list per configuration."""
    ordered = {}
    for name, c in (*LDPC.items(), *POLAR.items()):
        points = [(snr_db, *results[name, snr_db])
                  for snr_db in c.snr_db if (name, snr_db) in results]
        if points:
            ordered[name] = points
    RESULTS.write_text(
        '"""Block error counts. Generated by decoders/simulate.py; do not edit.\n\n'
        "configuration -> [(E_s/N_0 in dB, blocks, blocks decoded in iteration 1, 2, ..)]\n"
        '"""\n\nPOINTS = ' + pprint.pformat(ordered, width=100, compact=True, sort_dicts=False)
        + "\n", encoding="utf-8")


def load():
    if not RESULTS.exists():
        return {}
    return {(name, snr_db): (blocks, counts)
            for name, points in runpy.run_path(str(RESULTS))["POINTS"].items()
            for snr_db, blocks, counts in points}


def add(name, snr_db, result):
    """Stores one point; several runs may work on different points at the same time."""
    with open(__file__, encoding="utf-8") as lock:
        fcntl.flock(lock, fcntl.LOCK_EX)
        store({**load(), (name, snr_db): result})


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--jobs", type=int, default=3)
    parser.add_argument("--check", action="store_true", help="compare instead of writing")
    parser.add_argument("points", nargs="*", help="only these configurations or points")
    arguments = parser.parse_args()
    results, same = load(), True
    with concurrent.futures.ProcessPoolExecutor(arguments.jobs) as pool:
        for name, snr_db in selected(arguments.points):
            blocks, decoded = point(name, snr_db, pool)
            print(f"{name} {snr_db:5.1f} dB: {blocks - sum(decoded)} errors in {blocks}",
                  flush=True)
            if arguments.check:
                same &= results.get((name, snr_db)) == (blocks, decoded)
            else:
                add(name, snr_db, (blocks, decoded))
    if arguments.check:
        print("identical" if same else "DIFFERS")
    return 0 if same else 1


if __name__ == "__main__":
    sys.exit(main())
