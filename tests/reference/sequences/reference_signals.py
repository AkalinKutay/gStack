"""Pseudo-random reference signal sequences r(m), TS 38.211 V17.11.0.

PUSCH 6.4.1.1.1.1, PUCCH format 2 6.4.1.3.2.1, PDSCH 7.4.1.1.1, PDCCH 7.4.1.3.1, PBCH 7.4.1.4.1,
CSI-RS 7.4.1.5.2. All use the same QPSK mapping of the Gold sequence and differ in c_init.
Without the higher-layer parameter dmrs-Uplink/dmrs-Downlink the CDM group does not enter c_init
(lambda-bar = 0, n-bar_SCID = n_SCID).
"""

import numpy as np

from common import exact_trig
from sequences import gold

SYMBOLS_PER_SLOT = 14


def shared_channel_init(slot, symbol, n_id, n_scid):
    """PDSCH and PUSCH DM-RS."""
    return (2**17 * (SYMBOLS_PER_SLOT * slot + symbol + 1) * (2 * n_id + 1) + 2 * n_id
            + n_scid) % 2**31


def control_channel_init(slot, symbol, n_id):
    """PDCCH DM-RS and PUCCH format 2 DM-RS."""
    return (2**17 * (SYMBOLS_PER_SLOT * slot + symbol + 1) * (2 * n_id + 1) + 2 * n_id) % 2**31


def pbch_init(ssb_index, n_id_cell):
    """i_SSB-bar for L_max > 4: the three least significant bits of the SS/PBCH block index."""
    i = ssb_index % 8
    return 2**11 * (i + 1) * (n_id_cell // 4 + 1) + 2**6 * (i + 1) + n_id_cell % 4


def csi_rs_init(slot, symbol, n_id):
    return (2**10 * (SYMBOLS_PER_SLOT * slot + symbol + 1) * (2 * n_id + 1) + n_id) % 2**31


def sequence(c_init, length, start=0):
    """r(start) .. r(start + length - 1)."""
    c = gold.sequence(c_init, 2 * length, 2 * start).astype(np.int64)
    amplitude = exact_trig.unit(1, 8)[0]  # 1/sqrt(2)
    result = np.empty(length, dtype=np.complex128)
    result.real = amplitude * (1 - 2 * c[0::2])
    result.imag = amplitude * (1 - 2 * c[1::2])
    return result
