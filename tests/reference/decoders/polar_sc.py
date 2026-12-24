"""Successive cancellation decoding of the polar codes of TS 38.212 V17.13.0 clause 5.3.1.

LLR recursion with the exact check node rule, in double precision.
"""

import collections

import numpy as np

from coding import crc, polar
from decoders import channel

# u, decisions: [N][blocks]; c: [K][blocks] in the order of the encoder input.
Result = collections.namedtuple("Result", "u decisions c")


def check(a, b):
    """2*atanh(tanh(a/2)*tanh(b/2)), written so that large values neither overflow nor saturate."""
    return (np.sign(a) * np.sign(b) * np.minimum(np.abs(a), np.abs(b))
            + np.log1p(np.exp(-np.abs(a + b))) - np.log1p(np.exp(-np.abs(a - b))))


def decode_u(llr, chosen, parity):
    """(u, decision LLRs) for d = u*G_N; chosen: Q_I with the parity check positions."""
    length, blocks = llr.shape
    u = np.zeros((length, blocks), dtype=np.uint8)
    decisions = np.zeros((length, blocks))
    register = [np.zeros(blocks, dtype=np.uint8) for _ in range(5)]  # y_0 .. y_4 of clause 5.3.1.2

    def visit(first, values):
        """Decides u from index `first` on and returns the re-encoded bits of this branch."""
        if len(values) == 1:
            register.append(register.pop(0))
            decisions[first] = values[0]
            if first in parity:
                u[first] = register[0]
            elif first in chosen:
                u[first] = values[0] < 0
                register[0] = register[0] ^ u[first]
            return u[first:first + 1]
        half = len(values) // 2
        upper, lower = values[:half], values[half:]
        a = visit(first, check(upper, lower))
        b = visit(first + half, lower + (1.0 - 2.0 * a) * upper)
        return np.concatenate([a ^ b, b])

    visit(0, llr)
    return u, decisions


def decode(received, k, parameters):
    """received: LLRs [E][blocks] of the rate matched bits f of one code block with K bits."""
    length = 2 ** polar.code_exponent(k, len(received), parameters.n_max)
    chosen, parity = polar.bit_sets(length, k, len(received), parameters.n_pc, parameters.n_pc_wm)
    u, decisions = decode_u(channel.polar_codeword_llr(received, k, length), chosen, parity)
    c = np.empty((k, received.shape[1]), dtype=np.uint8)
    c[polar.interleave_input(np.arange(k), parameters.i_il)] = u[sorted(chosen - parity)]
    return Result(u, decisions, c)


def crc_holds(c, name):
    """Per block: the CRC attached to the K bits is correct."""
    return np.array([crc.remainder(column, name) == 0 for column in c.T])
