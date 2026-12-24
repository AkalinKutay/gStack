"""Scrambling with UCI placeholders, TS 38.211 V17.11.0 clauses 6.3.1.1 and 6.3.2.5.1."""

import numpy as np

from coding import small_block
from sequences import gold


def scramble(coded, rnti, n_id):
    """The bits of PUSCH or PUCCH format 2 after scrambling with c_init = n_RNTI*2^15 + n_ID."""
    output = []
    for bit, c in zip(coded.tolist(), gold.sequence(rnti * 2**15 + n_id, len(coded)).tolist()):
        if bit == small_block.PLACEHOLDER_X:
            output.append(1)
        elif bit == small_block.PLACEHOLDER_Y:
            output.append(output[-1])
        else:
            output.append((bit + c) % 2)
    return np.array(output, dtype=np.uint8)
