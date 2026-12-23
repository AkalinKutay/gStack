"""Rate matching for LDPC, TS 38.212 V17.13.0 clause 5.4.2, and concatenation, clause 5.5."""

import math
from fractions import Fraction

import numpy as np

K0_FACTORS = {1: (66, (0, 17, 33, 56)), 2: (50, (0, 13, 25, 43))}  # Table 5.4.2.1-2


def circular_buffer_size(n, tbs_lbrm, blocks):
    """N_cb; tbs_lbrm is None if I_LBRM = 0."""
    if tbs_lbrm is None:
        return n
    return min(n, math.floor(Fraction(tbs_lbrm) / (blocks * Fraction(2, 3))))


def start_position(graph, z, n_cb, rv):
    columns, factors = K0_FACTORS[graph]
    return factors[rv] * n_cb // (columns * z) * z


def output_lengths(g, layers, qm, blocks):
    """E_r for a transmission of all code blocks."""
    if g % (layers * qm):
        raise ValueError("G is not a multiple of N_L*Q_m")
    lengths = []
    for j in range(blocks):
        if j <= blocks - (g // (layers * qm)) % blocks - 1:
            symbols = g // (layers * qm * blocks)
        else:
            symbols = -(-g // (layers * qm * blocks))
        lengths.append(layers * qm * symbols)
    return lengths


def select_positions(null, n_cb, k0, e):
    """Index in d of every selected bit e_k."""
    null, positions, j = null.tolist(), [], 0
    while len(positions) < e:
        position = (k0 + j) % n_cb
        if not null[position]:
            positions.append(position)
        j += 1
    return np.array(positions)


def interleave(bits, qm):
    """Clause 5.4.2.2."""
    e = len(bits)
    result = np.empty_like(bits)
    for i in range(qm):
        for j in range(e // qm):
            result[i + j * qm] = bits[i * (e // qm) + j]
    return result


def rate_match(d, null, graph, z, n_cb, rv, e, qm):
    """(f, positions) of one code block."""
    positions = select_positions(null, n_cb, start_position(graph, z, n_cb, rv), e)
    return interleave(d[positions], qm), positions
