#!/usr/bin/env python3
"""Compare the reference decoders with those of Sionna.

    compare_sionna.py --peers DIR            compare; DIR/sionna/venv has Sionna installed
    compare_sionna.py --peers DIR --record   also write sionna_evidence.json

Without --peers the directory is $GSTACK_PEERS_DIR, where scripts/test/peers/fetch_peers.sh installs
the pinned commit. Without both nothing is compared: the script says so and exits with 77, which
ctest reports as skipped. A directory without that installation is a failure. The comparison runs in
the Python of that installation.

Both decoders get the same LLRs. Sionna's LDPC decoder uses the same row-serial schedule and the
exact check node rule, written with phi(x) = -ln(tanh(x/2)). That form loses accuracy as x grows and
is cut off at 28.3: up to 10 the results differ by less than 1e-6, at 20 already by 1e-2. Hence the
values are compared up to 10 and the signs everywhere, except where the LLR is 0.

sionna_evidence.json holds the versions and the counts of the last recorded run; a later run must
reach the same ones.
"""

import argparse
import importlib.util
import json
import os
import pathlib
import sys

import numpy as np

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1]))

from coding import ldpc, polar
from common import driver, stimulus, vecfile
from decoders import channel, ldpc_bp, polar_sc, simulate

EVIDENCE = pathlib.Path(__file__).resolve().parent / "sionna_evidence.json"
SKIPPED = 77
LLR_TOLERANCE, LARGEST_LLR = 1e-5, 10.0


def stored(name):
    return vecfile.read(driver.VECTORS / "decoders" / name)


# --- LDPC ------------------------------------------------------------------------------------


def sionna_ldpc(table, z, columns, llr, iterations):
    """A-posteriori LLRs [columns*Z][blocks] after a number of iterations."""
    import scipy.sparse
    import torch
    from sionna.phy.fec.ldpc import LDPCBPDecoder

    rows, places = [], []
    for i, row in enumerate(table):
        for column, shift in row:
            rows.append(i * z + np.arange(z))
            places.append(column * z + (np.arange(z) + shift) % z)
    rows, places = np.concatenate(rows), np.concatenate(places)
    matrix = scipy.sparse.csr_matrix((np.ones(len(rows)), (rows, places)),
                                     shape=(len(table) * z, columns * z))
    decoder = LDPCBPDecoder(matrix, cn_update="boxplus-phi", hard_out=False, num_iter=iterations,
                            cn_schedule=np.arange(len(table) * z).reshape(len(table), z),
                            llr_max=None, precision="double", device="cpu")
    # Its inputs and outputs are ln(P(1)/P(0)).
    return -decoder(torch.tensor(-llr.T.copy(), dtype=torch.float64)).numpy().T


def ldpc_start(c):
    return used_part(c["base_graph"], c["z"], channel.stored_ldpc_start(c))


def used_part(graph, z, llr):
    """(rows, LLRs without the columns that no row uses, number of columns)."""
    table = ldpc_bp.active_rows(graph, z, llr)
    columns = 1 + max(column for row in table for column, _ in row)
    return table, llr[:columns * z], columns


def never(hard, _):
    return np.zeros(hard.shape[2], dtype=bool)


def small_codes():
    """The stored cases with at most 5000 parity checks, every row of both base graphs included.
    Sionna visits every edge once per block row, so the larger codes would take many minutes."""
    for c in stored("ldpc_decode.vec").values():
        table, start, columns = ldpc_start(c)
        if len(table) * c["z"] <= 5000:
            yield c, table, start, columns


def compare_ldpc_llrs():
    """A-posteriori LLRs of every block after 1, 2 and 3 iterations."""
    count, equal, largest = 0, 0, 0.0
    for c, table, start, columns in small_codes():
        for iterations in (1, 2, 3):
            ours = ldpc_bp.decode(table, c["z"], start, iterations, never).posterior
            theirs = sionna_ldpc(table, c["z"], columns, start, iterations)
            inside = np.abs(ours) < LARGEST_LLR
            difference = np.where(inside, np.abs(ours - theirs), 0).max(axis=0)
            same_sign = (((ours < 0) == (theirs < 0)) | (np.abs(ours) < LLR_TOLERANCE)).all(axis=0)
            count += len(difference)
            equal += int(((difference < LLR_TOLERANCE) & same_sign).sum())
            largest = max(largest, float(difference.max()))
    print(f"ldpc_llrs: largest difference {largest:.1e}")
    return count, equal


def compare_ldpc_iterations():
    """Sionna needs exactly the stored number of iterations for every block."""
    count, equal = 0, 0
    for c, table, start, columns in small_codes():
        sent, size = c["info"][:, None], len(c["info"])
        for iterations in sorted(set(c["iterations"].tolist())):
            blocks = np.flatnonzero(c["iterations"] == iterations)
            right = [((sionna_ldpc(table, c["z"], columns, start[:, blocks], n)[:size] < 0)
                      == (sent == 1)).all(axis=0) for n in (iterations - 1, iterations) if n]
            equal += int((right[-1] & (~right[0] if len(right) == 2 else True)).sum())
            count += len(blocks)
    return count, equal


def compare_ldpc_error_rates():
    """Which of the same 400 noisy blocks are right after exactly 1, 2, 4, 8 and 16 iterations,
    without stopping early: one item is one block after one of these numbers."""
    count, equal = 0, 0
    for name, snr_db in (("tbs96_rate_0p21", -3.0), ("tbs96_rate_0p21", -2.5)):
        c = simulate.LDPC[name]
        start, sent = simulate.ldpc_blocks(name, snr_db, 0)
        table, start, columns = used_part(c.graph, c.z, start[:, :200])
        for n in (1, 2, 4, 8, 16):
            ours, theirs = (
                ((llr < 0)[:len(sent) * c.z] == sent.reshape(-1, 1)).all(axis=0) for llr in (
                    ldpc_bp.decode(table, c.z, start, n, never).posterior,
                    sionna_ldpc(table, c.z, columns, start, n)))
            print(f"{name} {snr_db} dB, {n} iterations: {np.sum(~ours)} and {np.sum(~theirs)} "
                  f"errors in {len(ours)}", flush=True)
            count += len(ours)
            equal += int((ours == theirs).sum())
    return count, equal


# --- Polar -----------------------------------------------------------------------------------


def sionna_polar(llr, information):
    """Hard decisions [K][blocks] of the successive cancellation decoder."""
    import torch
    from sionna.phy.fec.polar import PolarSCDecoder

    frozen = np.array(sorted(set(range(len(llr))) - set(information)))
    decoder = PolarSCDecoder(frozen, len(llr), precision="double", device="cpu")
    return decoder(torch.tensor(-llr.T.copy(), dtype=torch.float64)).numpy().T.astype(np.uint8)


def compare_polar():
    """All K decisions of a block, right or wrong. Sionna has no parity check bits: K > 30 only."""
    count, equal, wrong = 0, 0, 0
    cases = []
    for c in stored("polar_sc.vec").values():
        if not c["n_pc"]:
            llr = channel.from_vector(c["llr"])
            llr[c["known_zero"] == 1] = channel.KNOWN_ZERO
            cases.append((c["k"], c["e"], llr, c["decoded"].T, c["c"]))
    for name, c in simulate.POLAR.items():
        if c.k > 30:
            received, sent = simulate.polar_blocks(name, c.snr_db[2], 0)
            result = polar_sc.decode(received, c.k, polar.uci_parameters(c.k, c.e))
            llr = channel.polar_codeword_llr(received, c.k, len(result.u))
            cases.append((c.k, c.e, llr, result.c, sent))
    for k, e, llr, ours, sent in cases:
        chosen, _ = polar.bit_sets(len(llr), k, e, 0, 0)
        theirs = sionna_polar(llr, chosen)
        count += ours.shape[1]
        equal += int((ours == theirs).all(axis=0).sum())
        wrong += int((ours != sent[:, None]).any(axis=0).sum())
    print(f"polar_decisions: {wrong} of the {count} blocks have wrong bits")
    return count, equal


COMPARISONS = {
    "ldpc_llrs": compare_ldpc_llrs,
    "ldpc_iterations": compare_ldpc_iterations,
    "ldpc_error_rates": compare_ldpc_error_rates,
    "polar_decisions": compare_polar,
}


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--peers", default=os.environ.get("GSTACK_PEERS_DIR"),
                        help="directory with sionna/venv")
    parser.add_argument("--record", action="store_true", help="write sionna_evidence.json")
    arguments = parser.parse_args()
    if importlib.util.find_spec("sionna") is None:
        if not arguments.peers:
            print("SKIPPED: neither --peers DIR nor GSTACK_PEERS_DIR, nothing compared")
            return SKIPPED
        python = pathlib.Path(arguments.peers, "sionna", "venv", "bin", "python")
        if not python.is_file():
            print(f"FAILED: no Sionna installation, {python} does not exist")
            return 1
        os.execv(python, [str(python), "-I", "-B", __file__, "--peers", arguments.peers,
                          *(["--record"] if arguments.record else [])])

    import sionna
    import torch

    torch.set_num_threads(2)  # more threads only wait for each other on small tensors
    results, failed = {}, []
    for name, compare in COMPARISONS.items():
        items, equal = compare()
        results[name] = {"items": items, "equal": equal}
        print(f"{name}: {equal} of {items} equal", flush=True)
        if equal != items:
            failed.append(name)
    stamp = pathlib.Path(arguments.peers, "sionna", ".stamp")
    commit = stamp.read_text(encoding="utf-8").split()[0]
    evidence = {"source": "https://github.com/NVlabs/sionna", "commit": commit,
                "version": sionna.__version__, "comparisons": results}
    if arguments.record and not failed:
        EVIDENCE.write_text(json.dumps(evidence, indent=2) + "\n", encoding="utf-8")
    for name in failed:
        print(f"FAILED: {name} differs from the model")
    if json.loads(EVIDENCE.read_text(encoding="utf-8")) != evidence:
        print(f"FAILED: the result differs from {EVIDENCE.name}")
        return 1
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
