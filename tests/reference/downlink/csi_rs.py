"""One-port CSI-RS: rows 1 and 2 of Table 7.4.1.5.3-1, TS 38.211 V17.11.0 clause 7.4.1.5.

The mapping formula is missing from the V17.11.0 PDF; taken from V15.8.0.
"""

import math
from fractions import Fraction

import numpy as np

from common import decibel
from sequences import reference_signals


def elements(row, frequency_bitmap, density, start_crb, n_rb, odd_prbs=False):
    """[(CRB, subcarrier, m')] of one symbol.

    frequency_bitmap: bit i is b_i. density: 3 for row 1; 1 or 0.5 for row 2. With density 0.5 every
    second CRB carries the signal, even or odd ones (density.dot5 of TS 38.331 V17.18.0 6.3.2).
    """
    density = Fraction(density)
    k0 = next(i for i in range(12) if frequency_bitmap >> i & 1)
    if row == 1 and density == 3 and frequency_bitmap < 2**4:
        offsets = (k0, k0 + 4, k0 + 8)
    elif row == 2 and density in (1, Fraction(1, 2)) and frequency_bitmap < 2**12:
        offsets = (k0,)
    else:
        raise ValueError(f"row {row} with density {density}")
    result = []
    for n in range(start_crb, start_crb + n_rb):
        if density == Fraction(1, 2) and n % 2 != int(odd_prbs):
            continue
        for k_bar in offsets:  # one port: alpha = rho, k' = 0
            result.append((n, k_bar, math.floor(n * density) + math.floor(k_bar * density / 12)))
    return result


def write(grid, places, slot, symbol, n_id, power_db=0.0):
    c_init = reference_signals.csi_rs_init(slot, symbol, n_id)
    r = reference_signals.sequence(c_init, max(m for *_, m in places) + 1)
    grid.put(symbol, [grid.column(crb, k) for crb, k, _ in places],
             np.array([r[m] for *_, m in places]) * decibel.amplitude(power_db))
