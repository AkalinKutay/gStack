#!/usr/bin/env python3
"""Compare the PUSCH transmitter with the reference grids in the test data of Sionna.

    compare_sionna.py --sionna DIR            compare; DIR is a Sionna source tree
    compare_sionna.py --sionna DIR --record   also write sionna_evidence.json

Same rules as common/compare_sionna.py: without --sionna the tree is $GSTACK_PEERS_DIR/src/sionna,
without both the exit status is 77, a tree that does not exist is a failure, only data files are
read, and a later run must read the files of sionna_evidence.json and reach its numbers.

test/unit/nr/pusch_test_configs holds a transport block and the resource grid of every antenna port
for 83 configurations. The model has one layer and DM-RS of type 1 with one symbol; four of the
grids are like that and are compared element by element. In all 83 the data elements are compared.
"""

import argparse
import hashlib
import json
import math
import os
import pathlib
import pickle
import subprocess
import sys
from fractions import Fraction

import numpy as np

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1]))

from coding import shared_channel
from ofdm import modulation
from uplink import dmrs, pusch, scrambling, uci_multiplexing

URL = "https://github.com/NVlabs/sionna"
EVIDENCE = pathlib.Path(__file__).resolve().parent / "sionna_evidence.json"
SKIPPED = 77
TOLERANCE = 1e-5
# The grids use sqrt(2) for the DM-RS amplitude with 2 CDM groups without data; TS 38.214 Table
# 6.2.2-1 gives -3 dB, which clause 6.2.2 turns into 10^(3/20) = 1.4125.
DMRS_AMPLITUDE = {1: 1.0, 2: math.sqrt(2)}


class Arrays(pickle.Unpickler):
    """The files are object arrays, hence pickles. Nothing but NumPy arrays is admitted; the
    TensorFlow function found in them only wraps an array."""

    ADMITTED = {
        ("numpy.core.multiarray", "_reconstruct"):
            np.empty(0).__reduce__()[0],
        ("numpy", "ndarray"): np.ndarray,
        ("numpy", "dtype"): np.dtype,
        ("tensorflow.python.framework.ops", "convert_to_tensor"): lambda value, *_: value,
    }

    def find_class(self, module, name):
        if (module, name) not in self.ADMITTED:
            raise pickle.UnpicklingError(f"{module}.{name} is not admitted")
        return self.ADMITTED[module, name]


def load(path):
    """(transport block, grid[port][l][k])."""
    with path.open("rb") as file:
        np.lib.format.read_magic(file)
        np.lib.format.read_array_header_1_0(file)
        tb, grid = (np.asarray(item) for item in Arrays(file).load())
    grid = grid.reshape(grid.shape[0], 14, -1)
    return tb.reshape(-1).astype(np.uint8), np.moveaxis(grid, (2, 1), (0, 1))


def rate(pusch_settings):
    return Fraction(pusch_settings["tb"]["target_code_rate"])


def data_elements(pusch_settings):
    """True for the elements [l][k] of data. TS 38.211 6.4.1.1.3 for 14 symbols of mapping type A
    with dmrs-AdditionalPosition pos1."""
    settings, width = pusch_settings["dmrs"], 12 * pusch_settings["n_size_bwp"]
    double = settings["length"] == 2
    k = np.arange(width)
    group = k % 2 if settings["config_type"] == 1 else k % 6 // 2
    result = np.ones((14, width), dtype=bool)
    result[[2, 3, 10, 11] if double else [2, 11]] = (
        group >= settings["num_cdm_groups_without_data"])
    return result


def compare_data(cases):
    """Coding, scrambling, modulation, layer mapping and element mapping of the data. The precoding
    matrix is the least-squares fit; one matrix explains all elements only if they are right."""
    equal = 0
    for name, settings, tb, grid in cases:
        p = settings["pusch"]
        qm, layers = p["tb"]["num_bits_per_symbol"], p["num_layers"]
        where = data_elements(p)
        length = int(where.sum()) * qm * layers
        g = shared_channel.encode(tb, rate(p), qm, layers, length, [0])[3][0]
        bits = scrambling.scramble(g, p["n_rnti"], settings["carrier"]["n_cell_id"])
        labels = bits.reshape(-1, qm) @ (1 << np.arange(qm)[::-1])
        symbols = modulation.constellation(qm)[labels].reshape(-1, layers).T
        sent = grid[:, where]
        matrix = sent @ symbols.conj().T @ np.linalg.inv(symbols @ symbols.conj().T)
        difference = np.abs(matrix @ symbols - sent).max()
        if p["precoding"] == "non-codebook":
            difference = max(difference, np.abs(matrix - np.eye(layers)).max())
        equal += bool(difference < TOLERANCE)
        if difference >= TOLERANCE:
            print(f"  {name}: difference {difference:.4f}")
    return len(cases), equal


def compare_grids(cases):
    """Whole grids of one layer with DM-RS of type 1 in single symbols."""
    count, equal = 0, 0
    for name, settings, tb, grid in cases:
        p, d = settings["pusch"], settings["pusch"]["dmrs"]
        if (p["num_layers"], d["config_type"], d["length"]) != (1, 1, 1):
            continue
        grant = pusch.Grant(
            slot=settings["carrier"]["slot_number"], rnti=p["n_rnti"],
            data_scrambling_id=settings["carrier"]["n_cell_id"], dmrs_scrambling_id=d["n_id"],
            n_scid=d["n_scid"], prb=(tuple(range(p["n_size_bwp"])),),
            carrier_prb=p["n_size_bwp"], qm=p["tb"]["num_bits_per_symbol"], rate=rate(p),
            additional_position=d["additional_position"], dmrs_port=d["dmrs_port_set"][0],
            cdm_groups_without_data=d["num_cdm_groups_without_data"])
        sent = pusch.transmit(grant, tb)
        expected, groups = sent.grid.copy(), grant.cdm_groups_without_data
        expected[sent.owners == uci_multiplexing.DMRS] *= (DMRS_AMPLITUDE[groups]
                                                          / dmrs.amplitude(groups))
        difference = np.abs(expected - grid[0]).max()
        count += 1
        equal += bool(difference < TOLERANCE)
        print(f"  {name}: largest difference {difference:.1e}")
    return count, equal


COMPARISONS = {"data_elements": compare_data, "single_layer_grids": compare_grids}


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

    directory, content, cases = tree / "test/unit/nr/pusch_test_configs", hashlib.sha256(), []
    for path in sorted(directory.glob("*.npy")):  # one more .json has no grid
        settings = path.with_suffix(".json")
        content.update(settings.read_bytes() + path.read_bytes())
        cases.append((path.stem, json.loads(settings.read_text(encoding="utf-8")), *load(path)))

    results = {}
    for name, compare in COMPARISONS.items():
        items, equal = compare(cases)
        results[name] = {"items": items, "equal": equal}
        print(f"{name}: {equal} of {items} equal", flush=True)
    failed = [name for name, result in results.items()
              if result["equal"] != result["items"] or not result["items"]]
    commit = subprocess.run(["git", "-C", str(tree), "rev-parse", "HEAD"], check=True,
                            capture_output=True, encoding="utf-8").stdout.strip()
    evidence = {"source": URL, "commit": commit,
                "files": directory.relative_to(tree).as_posix(), "file_count": len(cases),
                "sha256": content.hexdigest(), "comparisons": results}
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
