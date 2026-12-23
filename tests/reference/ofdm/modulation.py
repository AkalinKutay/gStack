"""Modulation mapper, TS 38.211 V17.11.0 clauses 5.1.2 to 5.1.6."""

import math

import numpy as np

NORMALIZATION = {1: 2, 2: 2, 4: 10, 6: 42, 8: 170}


def _amplitude(signs):
    """One axis: s0*(4 - s1*(2 - s2)) and its shorter and longer forms, s = 1 - 2b."""
    value = 1
    for weight, sign in zip((2**i for i in range(1, len(signs))), reversed(signs[1:])):
        value = weight - sign * value
    return signs[0] * value


def modulate(bits, qm):
    """Symbols d(i); the first bit of a group is b(Q_m*i)."""
    groups = np.asarray(bits, dtype=np.int64).reshape(-1, qm)
    scale = math.sqrt(NORMALIZATION[qm])
    result = np.empty(len(groups), dtype=np.complex128)
    for i, group in enumerate(groups.tolist()):
        signs = [1 - 2 * b for b in group]
        in_phase = signs if qm == 1 else signs[0::2]
        quadrature = signs if qm == 1 else signs[1::2]
        result[i] = complex(_amplitude(in_phase) / scale, _amplitude(quadrature) / scale)
    return result


def constellation(qm):
    """Point of every label; b(0) is the most significant bit of the index."""
    labels = np.arange(2**qm)
    bits = labels[:, None] >> np.arange(qm - 1, -1, -1) & 1
    return modulate(bits.reshape(-1), qm)
