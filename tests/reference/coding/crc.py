"""CRC of TS 38.212 V17.13.0 clause 5.1."""

import numpy as np

# Exponents of the cyclic generator polynomials.
POLYNOMIALS = {
    "24A": (24, 23, 18, 17, 14, 11, 10, 7, 6, 5, 4, 3, 1, 0),
    "24B": (24, 23, 6, 5, 1, 0),
    "24C": (24, 23, 21, 20, 17, 15, 13, 12, 8, 4, 2, 1, 0),
    "16": (16, 12, 5, 0),
    "11": (11, 10, 9, 5, 0),
    "6": (6, 5, 0),
}


def length(name):
    return POLYNOMIALS[name][0]


def remainder(bits, name):
    """Remainder of a(D)*D^L as an integer; p_0 is its most significant bit."""
    size = length(name)
    low_terms = sum(1 << e for e in POLYNOMIALS[name] if e != size)
    mask, register = (1 << size) - 1, 0
    for bit in np.asarray(bits).tolist():
        feedback = (register >> (size - 1)) ^ bit
        register = (register << 1) & mask
        if feedback:
            register ^= low_terms
    return register


def parity(bits, name):
    """p_0 .. p_(L-1)."""
    size, value = length(name), remainder(bits, name)
    return np.array([(value >> (size - 1 - i)) & 1 for i in range(size)], dtype=np.uint8)


def attach(bits, name):
    """b_0 .. b_(A+L-1)."""
    return np.concatenate([np.asarray(bits, dtype=np.uint8), parity(bits, name)])
