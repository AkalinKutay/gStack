"""PUCCH formats 0, 1 and 2, TS 38.211 V17.11.0 clauses 6.3.2 and 6.4.1.3, without interlaces.

Every format returns the resource elements of the allocated resource blocks as [symbol][subcarrier]
with unit amplitude (beta_PUCCH = 1).
"""

import numpy as np

from common import exact_trig
from ofdm import modulation
from sequences import gold, low_papr, reference_signals
from uplink import scrambling, uci_coding
from uplink.tables_38211 import PUCCH1_DATA_SYMBOLS, PUCCH1_DMRS_SYMBOLS, PUCCH1_SEQUENCES
from uplink.tables_38213 import PUCCH0_SHIFTS, PUCCH0_SHIFTS_POSITIVE_SR

NEITHER, ENABLE, DISABLE = range(3)  # pucch-GroupHopping
SYMBOLS_PER_SLOT = 14


def _byte(c_init, start):
    """sum over m = 0..7 of 2^m * c(start + m)."""
    return sum(int(bit) << m for m, bit in enumerate(gold.sequence(c_init, 8, start)))


def base_sequence(group_hopping, n_id, slot, hop):
    """(u, v) of clause 6.3.2.2.1; hop is n_hop.

    v has no effect on one resource block: the sequences of length 12 come from Table 5.2.2.2-2,
    which has a single row per group u.
    """
    f_gh, f_ss, v = 0, n_id % 30, 0
    if group_hopping == ENABLE:
        f_gh = _byte(n_id // 30, 8 * (2 * slot + hop)) % 30
    elif group_hopping == DISABLE:
        v = int(gold.sequence(2**5 * (n_id // 30) + n_id % 30, 1, 2 * slot + hop)[0])
    return (f_gh + f_ss) % 30, v


def cyclic_shift(n_id, slot, symbol, m_0, m_cs):
    """12*alpha/(2*pi) of clause 6.3.2.2.2; symbol is l + l' (symbol number of the slot)."""
    return (m_0 + m_cs + _byte(n_id, 8 * SYMBOLS_PER_SLOT * slot + 8 * symbol)) % 12


def _sequence(slot, symbol, hop, group_hopping, n_id, m_0, m_cs):
    u, _ = base_sequence(group_hopping, n_id, slot, hop)
    shift = cyclic_shift(n_id, slot, symbol, m_0, m_cs)
    return low_papr.shifted(low_papr.base(u, 0, 12), shift, 12)


def format_0_shift(harq_ack, positive_sr):
    """m_CS, TS 38.213 V17.14.0 clauses 9.2.3, 9.2.4 and 9.2.5.1; harq_ack: 0 to 2 bits."""
    if not harq_ack:
        if not positive_sr:
            raise ValueError("a negative SR alone is not transmitted")
        return 0
    return dict(PUCCH0_SHIFTS_POSITIVE_SR if positive_sr else PUCCH0_SHIFTS)[tuple(harq_ack)]


def format_0(slot, start_symbol, symbols, hopping, group_hopping, n_id, m_0, m_cs):
    """Clause 6.3.2.3; symbols is 1 or 2, hopping changes the resource block after the first."""
    return np.stack([
        _sequence(slot, start_symbol + l, l if hopping else 0, group_hopping, n_id, m_0, m_cs)
        for l in range(symbols)])


def format_1(slot, start_symbol, symbols, hopping, group_hopping, n_id, m_0, occ_index, bits):
    """Clauses 6.3.2.4 and 6.4.1.3.1. A positive SR alone is bits = (0,), TS 38.213 9.2.4."""
    d = modulation.modulate(np.array(bits, dtype=np.uint8), len(bits))[0]
    lengths = [dict(table)[symbols] for table in (PUCCH1_DMRS_SYMBOLS, PUCCH1_DATA_SYMBOLS)]
    lengths = [row[1:] if hopping else row[:1] for row in lengths]
    first_hop = symbols // 2 if hopping else symbols  # clause 6.3.2.1

    output, used = [], [0, 0]  # symbols of the DM-RS and of the data before symbol l
    for l in range(symbols):
        hop, kind = int(l >= first_hop), l % 2
        spreading = lengths[kind][hop]
        m = used[kind] - (lengths[kind][0] if hop else 0)
        used[kind] += 1
        phi = PUCCH1_SEQUENCES[spreading][occ_index][m]
        r = _sequence(slot, start_symbol + l, hop, group_hopping, n_id, m_0, 0)
        spread = exact_trig.multiply(exact_trig.rational(np.array([phi]), spreading), r)
        output.append(exact_trig.multiply(d, spread) if kind else spread)
    if used != [sum(row) for row in lengths]:
        raise ValueError("symbol count of Tables 6.3.2.4.1-1 and 6.4.1.3.1.1-1")
    return np.stack(output)


def format_2_length(symbols, blocks):
    """E_tot, TS 38.212 V17.13.0 Table 6.3.1.4-1."""
    return 16 * symbols * blocks


def format_2(slot, start_symbol, crb, blocks, uci, rnti, n_id, n_id_dmrs):
    """(elements, coded bits), clauses 6.3.2.5 and 6.4.1.3.2. crb: first common resource block of
    every symbol; uci: HARQ-ACK, SR and CSI bits in this order (TS 38.212 6.3.1.1.3)."""
    coded = uci_coding.encode(uci, format_2_length(len(crb), blocks), 2)
    source = iter(modulation.modulate(scrambling.scramble(coded, rnti, n_id), 2))
    output = np.zeros((len(crb), 12 * blocks), dtype=np.complex128)
    for l, first in enumerate(crb):
        c_init = reference_signals.control_channel_init(slot, start_symbol + l, n_id_dmrs)
        output[l, 1::3] = reference_signals.sequence(c_init, 4 * blocks, 4 * first)
        for k in range(12 * blocks):
            if k % 3 != 1:
                output[l, k] = next(source)
    return output, coded
