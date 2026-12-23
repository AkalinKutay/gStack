"""LDPC encoding, TS 38.212 V17.13.0 clause 5.3.2.

The parity bits are the solution of H*[c w]^T = 0. The first four block rows are solved as a linear
system over GF(2) by elimination, so nothing is assumed about the shape of the core matrix. In every
later row the last block column is the identity and occurs nowhere else, which leaves one unknown.
"""

import functools

import numpy as np

from coding.tables_38212 import BASE_GRAPH_1, BASE_GRAPH_2, LIFTING_SIZES

GRAPHS = {1: (BASE_GRAPH_1, 46, 68, 22), 2: (BASE_GRAPH_2, 42, 52, 10)}
CORE_ROWS = 4


def set_index(z):
    return next(i for i, sizes in enumerate(LIFTING_SIZES) if z in sizes)


@functools.lru_cache(maxsize=None)
def shifts(graph, z):
    """For every block row the list of (block column, P_ij)."""
    entries, rows, _, _ = GRAPHS[graph]
    result, i_ls = [[] for _ in range(rows)], set_index(z)
    for row, column, values in entries:
        result[row].append((column, values[i_ls] % z))
    return result


def rotate(block, shift):
    """I(P)*x: row r of the identity shifted right P times has its one in column (r+P) mod Z."""
    return np.roll(block, -shift)


def check(graph, z, codeword):
    """H*x for the full codeword (first 2Z bits included); all zero for a valid one."""
    _, _, columns, _ = GRAPHS[graph]
    blocks = np.asarray(codeword, dtype=np.uint8).reshape(columns, z)
    return np.stack([
        functools.reduce(np.bitwise_xor, (rotate(blocks[c], p) for c, p in row))
        for row in shifts(graph, z)])


def _solve(equations, unknowns):
    """Gauss-Jordan over GF(2). Bit u of an equation is unknown u, bit `unknowns` the right side."""
    words = unknowns // 64 + 1
    matrix = np.frombuffer(b"".join(e.to_bytes(8 * words, "little") for e in equations),
                           dtype="<u8").reshape(unknowns, words).copy()

    def column(index):
        return matrix[:, index // 64] >> np.uint64(index % 64) & np.uint64(1)

    for index in range(unknowns):
        pivot = index + int(np.argmax(column(index)[index:]))
        matrix[[index, pivot]] = matrix[[pivot, index]]
        affected = column(index).astype(bool)
        if not affected[index]:
            raise ValueError("the core matrix is singular")
        affected[index] = False
        matrix[affected] ^= matrix[index]
    return column(unknowns).astype(np.uint8)


def codeword(graph, z, info):
    """[c w] for the K information bits c with filler bits set to zero."""
    _, rows, columns, info_columns = GRAPHS[graph]
    blocks = np.zeros((columns, z), dtype=np.uint8)
    blocks[:info_columns] = np.asarray(info, dtype=np.uint8).reshape(info_columns, z)
    table = shifts(graph, z)

    unknowns, equations = CORE_ROWS * z, []
    for row in table[:CORE_ROWS]:
        known = np.zeros(z, dtype=np.uint8)
        for column, shift in row:
            if column < info_columns:
                known ^= rotate(blocks[column], shift)
        for r in range(z):
            equation = int(known[r]) << unknowns
            for column, shift in row:
                if column >= info_columns:
                    equation ^= 1 << ((column - info_columns) * z + (r + shift) % z)
            equations.append(equation)
    core = slice(info_columns, info_columns + CORE_ROWS)
    blocks[core] = _solve(equations, unknowns).reshape(CORE_ROWS, z)

    for index in range(CORE_ROWS, rows):
        *known, (last, shift) = table[index]
        if last != info_columns + index or shift != 0:
            raise ValueError(f"row {index} does not end with an identity block")
        for column, p in known:
            blocks[last] ^= rotate(blocks[column], p)
    return blocks.reshape(-1)


def encode(graph, z, info_bits):
    """(d, null): the N output bits and the mask of <NULL> positions, whose bits are returned as 0.

    info_bits are the K' bits before filler insertion.
    """
    k = GRAPHS[graph][3] * z
    info = np.zeros(k, dtype=np.uint8)
    info[:len(info_bits)] = info_bits
    full = codeword(graph, z, info)
    null = np.zeros(len(full), dtype=bool)
    null[len(info_bits):k] = True
    return full[2 * z:], null[2 * z:]
