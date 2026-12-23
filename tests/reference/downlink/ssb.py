"""SS/PBCH block for L_max = 8 (Case C, 30 kHz).

TS 38.212 V17.13.0 clause 7.1; TS 38.211 V17.11.0 clauses 7.3.3 and 7.4.3; TS 38.213 V17.14.0
clause 4.1.
"""

import numpy as np

from coding import crc, polar
from common import decibel
from downlink.tables_38212 import PBCH_PAYLOAD_INTERLEAVER
from ofdm import modulation
from sequences import gold, reference_signals, sync

MIB_BITS = 24
CODED_BITS = 864
SUBCARRIERS = 240
FIRST_SYMBOLS = [first + 14 * n for n in range(4) for first in (2, 8)]  # within the half frame

# Position in the interleaver input order of the SFN bits that select the scrambling offset: the six
# bits of the MIB come first, then the 4th, 3rd, 2nd and 1st LSB.
_SFN_3RD_LSB, _SFN_2ND_LSB, _HALF_FRAME = 7, 8, 10


def payload(mib, sfn, half_frame, k_ssb):
    """a_0 .. a_31 after the interleaver of clause 7.1.1.

    mib holds the 24 bits of the BCCH-BCH message. Bit 0 is the CHOICE index of the message and bits
    1 to 6 are systemFrameNumber (TS 38.331 V17.18.0 clause 6.2.2); they are taken from sfn here.
    """
    sfn_bits = [sfn >> i & 1 for i in range(9, -1, -1)]
    message = [int(b) for b in mib]
    message[1:7] = sfn_bits[:6]
    extended = message + sfn_bits[6:] + [half_frame, k_ssb >> 4 & 1, 0, 0]

    g, a = PBCH_PAYLOAD_INTERLEAVER, np.zeros(32, dtype=np.uint8)
    j_sfn, j_ssb, j_other = 0, 11, 14
    for i, bit in enumerate(extended):
        if 1 <= i <= 6 or 24 <= i <= 27:
            a[g[j_sfn]] = bit
            j_sfn += 1
        elif i == 28:
            a[g[_HALF_FRAME]] = bit
        elif 29 <= i <= 31:
            a[g[j_ssb]] = bit
            j_ssb += 1
        else:
            a[g[j_other]] = bit
            j_other += 1
    return a


def scramble_payload(a, sfn, n_id):
    """a' of clause 7.1.2. The unscrambled bits are found by their place in the interleaver."""
    size = len(a) - 3
    v = sfn >> 1 & 3
    c = gold.sequence(n_id, size, v * size)
    clear = {PBCH_PAYLOAD_INTERLEAVER[j] for j in (_SFN_3RD_LSB, _SFN_2ND_LSB, _HALF_FRAME)}
    result, j = a.copy(), 0
    for i in range(len(a)):
        if i not in clear:
            result[i] ^= c[j]
            j += 1
    return result


def information_bits(mib, sfn, half_frame, k_ssb, n_id):
    """The K = 56 bits at the input of the channel coder."""
    return crc.attach(scramble_payload(payload(mib, sfn, half_frame, k_ssb), sfn, n_id), "24C")


def coded_bits(c, n_id, block_index):
    """b~(0) .. b~(863): polar code, rate matching and the scrambling of TS 38.211 7.3.3.1."""
    f = polar.encode(c, CODED_BITS, polar.DOWNLINK).f
    return f ^ gold.sequence(n_id, CODED_BITS, block_index % 8 * CODED_BITS)


def block(c, n_id, block_index, pss_offset_db=0.0):
    """Four symbols by 240 subcarriers of Table 7.4.3.1-1, relative to the SSS amplitude."""
    result = np.zeros((4, SUBCARRIERS), dtype=np.complex128)
    result[0, 56:183] = decibel.amplitude(pss_offset_db) * sync.pss(n_id % 3)
    result[2, 56:183] = sync.sss(n_id // 3, n_id % 3)

    v = n_id % 4
    outer = [k for k in range(SUBCARRIERS) if k < 48 or k >= 192]
    elements = [(l, k) for l, allowed in ((1, range(SUBCARRIERS)), (2, outer), (3, range(SUBCARRIERS)))
                for k in allowed]
    dmrs = [(l, k) for l, k in elements if k % 4 == v]
    data = [(l, k) for l, k in elements if k % 4 != v]
    symbols = modulation.modulate(coded_bits(c, n_id, block_index), 2)
    pilots = reference_signals.sequence(reference_signals.pbch_init(block_index, n_id), len(dmrs))
    for places, values in ((data, symbols), (dmrs, pilots)):
        if len(places) != len(values):
            raise ValueError("PBCH mapping does not fill the block")
        for (l, k), value in zip(places, values):
            result[l, k] = value
    return result


def first_subcarrier(offset_to_point_a, k_ssb):
    """Subcarrier 0 of the block counted from point A in 30 kHz subcarriers (both inputs: 15 kHz)."""
    if (12 * offset_to_point_a + k_ssb) % 2:
        raise ValueError("the block is not on the 30 kHz grid")
    return (12 * offset_to_point_a + k_ssb) // 2


def overlapping_crbs(offset_to_point_a, k_ssb):
    """CRBs that contain at least one subcarrier of the block."""
    first = first_subcarrier(offset_to_point_a, k_ssb)
    return range(first // 12, (first + SUBCARRIERS - 1) // 12 + 1)


def place(grid, symbols, block_index, offset_to_point_a, k_ssb):
    """Writes the block into its slot; elements set to zero by the table stay reserved."""
    start = first_subcarrier(offset_to_point_a, k_ssb) - 12 * grid.offset_to_carrier
    first_symbol = FIRST_SYMBOLS[block_index] % 14
    for l in range(4):
        grid.put(first_symbol + l, start + np.arange(SUBCARRIERS), symbols[l])
