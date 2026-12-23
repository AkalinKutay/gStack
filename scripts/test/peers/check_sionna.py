"""Checks that sionna.phy works and matches its reference data (check_peers.sh).

usage: check_sionna.py <test data directory>
"""

import sys
from pathlib import Path

import numpy as np
import sionna
import torch
from sionna.phy.nr import TBEncoder


def main():
    files = sorted(Path(sys.argv[1], "unit/nr/tb_refs").glob("*.npz"))
    if not files:
        raise SystemExit("no transport block references")
    for file in files:
        ref = np.load(file)
        encoder = TBEncoder(
            num_coded_bits=ref["c_ref"].shape[1],
            target_tb_size=ref["u_ref"].shape[1],
            target_coderate=float(ref["coderate"]),
            num_bits_per_symbol=int(ref["num_bits_per_symbol"]),
            num_layers=int(ref["num_layers"]),
            n_rnti=int(ref["n_rnti"]),
            n_id=int(ref["n_id"]),
            channel_type="PUSCH",
            codeword_index=0,
            use_scrambler=True,
            device="cpu",
        )
        coded = encoder(torch.tensor(ref["u_ref"], dtype=encoder.dtype)).numpy()
        if not np.array_equal(coded, ref["c_ref"]):
            raise SystemExit(f"{file.name}: coded bits differ")
    versions = f"sionna {sionna.__version__}, torch {torch.__version__}"
    print(f"{versions}: {len(files)} transport blocks match")


if __name__ == "__main__":
    main()
