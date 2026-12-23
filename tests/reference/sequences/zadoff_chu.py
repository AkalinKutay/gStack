"""PRACH preambles with L_RA = 139, TS 38.211 V17.11.0 clause 6.3.3.1, unrestricted sets.

Table 6.3.3.1-2 lists no restricted sets for the short formats.
"""

import numpy as np

from common import exact_trig
from sequences.tables_38211 import PRACH_NCS_139, PRACH_ROOT_139

LENGTH = 139


def time_domain(u, cyclic_shift):
    """x_u,v(n)."""
    i = (np.arange(LENGTH) + cyclic_shift) % LENGTH
    return exact_trig.rational(-u * i * (i + 1), 2 * LENGTH)


def frequency_domain(u, cyclic_shift):
    """y_u,v(n): the DFT of x_u,v written as the sum of the clause.

    Both factors are roots of unity of order 2*L_RA, so the exponents are added as integers.
    """
    roots, n = exact_trig.table(2 * LENGTH), np.arange(LENGTH)
    total = np.zeros(LENGTH, dtype=np.complex128)
    for m in range(LENGTH):
        i = (m + cyclic_shift) % LENGTH
        total += roots[(-u * i * (i + 1) - 2 * m * n) % (2 * LENGTH)]
    return total


def preambles(root_sequence_index, zero_correlation_zone):
    """The 64 pairs (u, C_v) in preamble index order."""
    n_cs = PRACH_NCS_139[zero_correlation_zone]
    shifts = [v * n_cs for v in range(LENGTH // n_cs)] if n_cs else [0]
    result, logical = [], root_sequence_index
    while len(result) < 64:
        result += [(PRACH_ROOT_139[logical % (LENGTH - 1)], shift) for shift in shifts]
        logical += 1
    return result[:64]
