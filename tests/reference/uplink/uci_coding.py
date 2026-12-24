"""Channel coding of one UCI part, TS 38.212 V17.13.0 6.3.1.2-6.3.1.5 and 6.3.2.2-6.3.2.5."""

import numpy as np

from coding import polar, small_block


def encode(bits, length, qm):
    """`length` coded bits; the placeholders x and y of 1 and 2 bit parts are still in place."""
    bits = np.asarray(bits, dtype=np.uint8)
    if len(bits) >= 12:
        return polar.encode_uci(bits, length)[2]
    if len(bits) >= 3:
        code = small_block.encode(bits.tolist())
    elif len(bits) == 2:
        code = small_block.encode_two(int(bits[0]), int(bits[1]), qm)
    else:
        code = small_block.encode_one(int(bits[0]), qm)
    return small_block.rate_match(code, length)
