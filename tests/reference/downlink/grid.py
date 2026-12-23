"""One slot of the resource grid, 14 symbols by 12*N_RB subcarriers.

Resource blocks are addressed as common resource blocks (CRB, TS 38.211 V17.11.0 clause 4.4.4.3);
the grid starts at CRB offset_to_carrier.
"""

import numpy as np

SYMBOLS = 14


class SlotGrid:
    def __init__(self, n_rb, offset_to_carrier=0):
        self.n_rb = n_rb
        self.offset_to_carrier = offset_to_carrier
        self.values = np.zeros((SYMBOLS, 12 * n_rb), dtype=np.complex128)
        self.used = np.zeros(self.values.shape, dtype=bool)

    def column(self, crb, subcarrier=0):
        return 12 * (crb - self.offset_to_carrier) + subcarrier

    def put(self, symbol, columns, values):
        """Writes resource elements; two signals on one element are an error of the caller."""
        columns = np.asarray(columns)
        if columns.min() < 0 or columns.max() >= 12 * self.n_rb:
            raise ValueError("resource element outside the carrier")
        if self.used[symbol, columns].any():
            raise ValueError(f"resource elements of symbol {symbol} are used twice")
        self.used[symbol, columns] = True
        self.values[symbol, columns] = values
