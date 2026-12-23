"""Polar coding, TS 38.212 V17.13.0 clauses 5.2.1, 5.3.1 and 5.4.1, and the UCI use of clause 6.3.1."""

import collections
import functools
import math
from fractions import Fraction

import numpy as np

from coding import crc
from coding.tables_38212 import POLAR_INTERLEAVER, POLAR_SEQUENCE, POLAR_SUB_BLOCK

# n_pc_wm counts the parity check bits placed by minimum row weight.
Parameters = collections.namedtuple("Parameters", "n_max i_il n_pc n_pc_wm i_bil")
Encoded = collections.namedtuple("Encoded", "n u d e f info_set parity_set")

DOWNLINK = Parameters(n_max=9, i_il=1, n_pc=0, n_pc_wm=0, i_bil=0)  # clauses 7.1.4, 7.1.5, 7.3.3, 7.3.4


def uci_parameters(k, e):
    """Clauses 6.3.1.3.1 and 6.3.1.4.1."""
    if 18 <= k <= 25:
        return Parameters(10, 0, 3, 1 if e - k + 3 > 192 else 0, 1)
    if k > 30:
        return Parameters(10, 0, 0, 0, 1)
    raise ValueError(f"no UCI polar code for K = {k}")


def _ceil_log2(value):
    n = 0
    while 2**n < value:
        n += 1
    return n


def code_exponent(k, e, n_max):
    """n with N = 2^n."""
    rounded = _ceil_log2(e)
    if e <= Fraction(9, 8) * 2 ** (rounded - 1) and Fraction(k, e) < Fraction(9, 16):
        n1 = rounded - 1
    else:
        n1 = rounded
    return max(min(n1, _ceil_log2(8 * k), n_max), 5)


def interleave_input(c, i_il):
    """Clause 5.3.1.1."""
    k = len(c)
    if not i_il:
        return c.copy()
    offset = len(POLAR_INTERLEAVER) - k
    return c[[value - offset for value in POLAR_INTERLEAVER if value >= offset]]


@functools.lru_cache(maxsize=None)
def generator(n):
    """G_N, the n-th Kronecker power of G_2."""
    matrix = np.array([[1]], dtype=np.uint8)
    for _ in range(n):
        matrix = np.kron(matrix, np.array([[1, 0], [1, 1]], dtype=np.uint8))
    return matrix


def sub_block_index(length):
    """J(n) of clause 5.4.1.1."""
    size = length // 32
    return [POLAR_SUB_BLOCK[32 * n // length] * size + n % size for n in range(length)]


def bit_sets(length, k, e, n_pc, n_pc_wm):
    """(information positions including parity check bits, parity check positions)."""
    index, frozen = sub_block_index(length), set()
    if e < length:
        if Fraction(k, e) <= Fraction(7, 16):  # puncturing
            frozen.update(index[:length - e])
            if e >= Fraction(3 * length, 4):
                limit = math.ceil(Fraction(3 * length, 4) - Fraction(e, 2))
            else:
                limit = math.ceil(Fraction(9 * length, 16) - Fraction(e, 4))
            frozen.update(range(limit))
        else:  # shortening
            frozen.update(index[e:])
    candidates = [q for q in POLAR_SEQUENCE if q < length and q not in frozen]
    chosen = candidates[len(candidates) - (k + n_pc):]  # ascending reliability
    if len(chosen) != k + n_pc:
        raise ValueError("not enough positions")

    parity = chosen[:n_pc - n_pc_wm]
    if n_pc_wm:
        remaining = chosen[n_pc:]
        weights = [2 ** bin(q).count("1") for q in remaining]
        lightest = [q for q, weight in zip(remaining, weights) if weight == min(weights)]
        parity = parity + lightest[-n_pc_wm:]
    return set(chosen), set(parity)


def map_input(c, length, chosen, parity):
    """u of clause 5.3.1.2."""
    u, k, y = np.zeros(length, dtype=np.uint8), 0, [0] * 5
    for n in range(length):
        y = y[1:] + y[:1]
        if n in chosen:
            if n in parity:
                u[n] = y[0]
            else:
                u[n] = c[k]
                k += 1
                y[0] ^= int(u[n])
    return u


def select_bits(y, k, e):
    """Clause 5.4.1.2."""
    length = len(y)
    if e >= length:
        return y[np.arange(e) % length]
    if Fraction(k, e) <= Fraction(7, 16):
        return y[length - e:]
    return y[:e]


def interleave_output(bits):
    """Triangular interleaver of clause 5.4.1.3."""
    e = len(bits)
    side = next(t for t in range(e + 1) if t * (t + 1) // 2 >= e)
    rows, k = [], 0
    for i in range(side):
        rows.append([k + j if k + j < e else None for j in range(side - i)])
        k += side - i
    order = [rows[i][j] for j in range(side) for i in range(side - j) if rows[i][j] is not None]
    return bits[order]


def encode(c, e, parameters):
    """One code block: channel coding and rate matching to e bits."""
    c, k = np.asarray(c, dtype=np.uint8), len(c)
    n = code_exponent(k, e, parameters.n_max)
    length = 2**n
    chosen, parity = bit_sets(length, k, e, parameters.n_pc, parameters.n_pc_wm)
    u = map_input(interleave_input(c, parameters.i_il), length, chosen, parity)
    d = np.bitwise_xor.reduce(generator(n)[u == 1], axis=0)
    selected = select_bits(d[sub_block_index(length)], k, e)
    f = interleave_output(selected) if parameters.i_bil else selected
    return Encoded(n, u, d, selected, f, sorted(chosen), sorted(parity))


def uci_segment(a, e_uci):
    """Code blocks with CRC, clauses 6.3.1.2.1 and 5.2.1, for A >= 12."""
    size = len(a)
    blocks = 2 if (size >= 360 and e_uci >= 1088) or size >= 1013 else 1
    padded = -(-size // blocks) * blocks
    bits = np.concatenate([np.zeros(padded - size, dtype=np.uint8), np.asarray(a, dtype=np.uint8)])
    name = "6" if size <= 19 else "11"
    return [crc.attach(part, name) for part in bits.reshape(blocks, -1)]


def encode_uci(a, e_uci):
    """g_0 .. g_(G-1) of clauses 6.3.1.2-6.3.1.5 for one polar coded UCI part."""
    blocks = uci_segment(a, e_uci)
    e = e_uci // len(blocks)
    coded = [encode(c, e, uci_parameters(len(c), e)) for c in blocks]
    tail = np.zeros(e_uci % len(blocks), dtype=np.uint8)
    return blocks, coded, np.concatenate([block.f for block in coded] + [tail])
