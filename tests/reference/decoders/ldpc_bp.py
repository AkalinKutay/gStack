"""LDPC belief propagation: sum-product with the exact check node rule, in double precision.

The block rows are processed one after the other and every row already uses the results of the rows
before it (row-serial schedule). Nothing is quantized; |message| is limited to about 37, where tanh
reaches 1 in double precision.
"""

import collections

import numpy as np

from coding import ldpc

LARGEST = np.nextafter(1.0, 0.0)

# posterior: LLRs [columns*Z][blocks] after the last iteration of the block, bits: their hard
# decisions; iterations: number after which `accept` held, 0 if it never did.
Result = collections.namedtuple("Result", "bits iterations posterior")


def active_rows(graph, z, codeword_llr):
    """The rows that can change a decision: the four core rows and every later row up to the last
    one whose own parity column was received. The others only see a parity bit with LLR 0."""
    _, rows, columns, info_columns = ldpc.GRAPHS[graph]
    received = np.asarray(codeword_llr).reshape(columns, -1).any(axis=1)
    last = int(np.flatnonzero(received)[-1])
    return ldpc.shifts(graph, z)[:min(rows, max(ldpc.CORE_ROWS, last - info_columns + 1))]


def check_messages(incoming):
    """tanh(c_e/2) = product of tanh(v/2) over the other edges."""
    t = [np.tanh(0.5 * v) for v in incoming]
    after = [None] * len(t)
    product = np.ones_like(t[0])
    for i in range(len(t) - 1, -1, -1):
        after[i] = product
        product = product * t[i]
    outgoing, product = [], np.ones_like(t[0])
    for i, value in enumerate(t):
        outgoing.append(2.0 * np.arctanh(np.clip(product * after[i], -LARGEST, LARGEST)))
        product = product * value
    return outgoing


def parity_holds(table, hard):
    """Per block: every parity check of the rows in `table` is satisfied; hard:
    [columns][Z][blocks]."""
    good = np.ones(hard.shape[2], dtype=bool)
    for row in table:
        total = np.zeros(hard.shape[1:], dtype=bool)
        for column, shift in row:
            total ^= np.roll(hard[column], -shift, axis=0)
        good &= ~total.any(axis=0)
    return good


def decode(table, z, codeword_llr, max_iterations, accept=None):
    """table: [(block column, shift)] per block row, as coding.ldpc.shifts; codeword_llr:
    [columns*Z][blocks]. accept(hard, blocks) -> one bool per block; default: all checks hold."""
    count = codeword_llr.shape[1]
    total = np.array(codeword_llr, dtype=np.float64).reshape(-1, z, count)
    messages = [[np.zeros((z, count)) for _ in row] for row in table]
    posterior = np.zeros((total.shape[0] * z, count))
    iterations, open_blocks = np.zeros(count, dtype=np.int64), np.arange(count)

    for iteration in range(1, max_iterations + 1):
        for index, row in enumerate(table):
            incoming = [np.roll(total[column], -shift, axis=0) - old
                        for (column, shift), old in zip(row, messages[index])]
            messages[index] = check_messages(incoming)
            for (column, shift), v, new in zip(row, incoming, messages[index]):
                total[column] = np.roll(v + new, shift, axis=0)
        hard = total < 0
        good = accept(hard, open_blocks) if accept else parity_holds(table, hard)
        finished = good if iteration < max_iterations else np.ones_like(good)
        posterior[:, open_blocks[finished]] = total[:, :, finished].reshape(
            len(posterior), int(finished.sum()))
        iterations[open_blocks[good]] = iteration
        if finished.all():
            break
        if finished.any():
            total = total[:, :, ~finished]
            messages = [[old[:, ~finished] for old in row] for row in messages]
            open_blocks = open_blocks[~finished]
    return Result((posterior < 0).astype(np.uint8), iterations, posterior)
