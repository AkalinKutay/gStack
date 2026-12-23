"""Channel coding of small block lengths, TS 38.212 V17.13.0 clauses 5.3.3 and 5.4.3."""

import numpy as np

from coding.tables_38212 import SMALL_BLOCK_BASIS

# Placeholders of Tables 5.3.3.1-1 and 5.3.3.2-1, resolved by the scrambling of TS 38.211 6.3.1.1.
PLACEHOLDER_X = 2
PLACEHOLDER_Y = 3


def encode_one(c0, qm):
    """Table 5.3.3.1-1."""
    return np.array([c0, PLACEHOLDER_Y][:qm] + [PLACEHOLDER_X] * (qm - 2), dtype=np.uint8)


def encode_two(c0, c1, qm):
    """Table 5.3.3.2-1."""
    c2 = (c0 + c1) % 2
    if qm == 1:
        return np.array([c0, c1, c2], dtype=np.uint8)
    pairs = ((c0, c1), (c2, c0), (c1, c2))
    return np.array([bit for pair in pairs for bit in (*pair, *[PLACEHOLDER_X] * (qm - 2))],
                    dtype=np.uint8)


def encode(c):
    """(32, K) code for 3 <= K <= 11."""
    if not 3 <= len(c) <= 11:
        raise ValueError(f"K = {len(c)}")
    return np.array([sum(ck * row[k] for k, ck in enumerate(c)) % 2 for row in SMALL_BLOCK_BASIS],
                    dtype=np.uint8)


def rate_match(d, e):
    return np.asarray(d)[np.arange(e) % len(d)]
