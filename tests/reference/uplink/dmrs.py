"""PUSCH DM-RS without transform precoding, TS 38.211 V17.11.0 clause 6.4.1.1: configuration type 1,
single symbol (antenna ports 0 to 3)."""

from common import decibel
from sequences import reference_signals
from uplink.tables_38211 import PUSCH_DMRS_POSITIONS, PUSCH_DMRS_POSITIONS_HOPPING

# TS 38.214 V17.16.0 Table 6.2.2-1: ratio of PUSCH EPRE to DM-RS EPRE in dB.
EPRE_RATIO_DB = {1: 0, 2: -3}


def amplitude(groups_without_data):
    """beta_PUSCH^DMRS of TS 38.214 clause 6.2.2."""
    return decibel.amplitude(-EPRE_RATIO_DB[groups_without_data])


def hop_lengths(symbols, hopping):
    """TS 38.214 V17.16.0 clause 6.3.1."""
    return [symbols // 2, symbols - symbols // 2] if hopping else [symbols]


def positions(mapping_type, start_symbol, symbols, additional_position, type_a_position=2,
              hopping=False):
    """DM-RS symbols of every hop as OFDM symbol numbers of the slot."""
    if mapping_type == "A" and start_symbol != 0:
        raise ValueError("mapping type A starts in symbol 0")  # TS 38.214 Table 6.1.2.1-1
    if not hopping:
        # Type A counts l_d from the start of the slot, type B from the start of the PUSCH; type A
        # PUSCH starts there as well.
        row = dict(PUSCH_DMRS_POSITIONS)[symbols][4 * (mapping_type == "B") + additional_position]
        # Clause 6.4.1.1.3: with type A, pos3 needs dmrs-TypeA-Position pos2.
        if row is None or (mapping_type, additional_position, type_a_position) == ("A", 3, 3):
            raise ValueError("no DM-RS position")
        first = type_a_position if mapping_type == "A" else 0
        return [[start_symbol + first, *(start_symbol + l for l in row)]]

    # Clause 6.4.1.1.3: with hopping, pos1 is assumed whenever the parameter is not pos0.
    column = 2 * (2 if mapping_type == "B" else type_a_position - 2) + min(additional_position, 1)
    result, start = [], start_symbol
    for hop, length in enumerate(hop_lengths(symbols, True)):
        row = dict(PUSCH_DMRS_POSITIONS_HOPPING)[length][column][hop]
        if row is None:
            raise ValueError("no DM-RS position")
        result.append([start + l for l in row])
        start += length
    return result


def resource_block(slot, symbol, crb, port, n_id, n_scid):
    """{subcarrier: value} of one resource block; crb counts from common resource block 0."""
    delta = port // 2  # Table 6.4.1.1.3-1: CDM group = Delta; w_f(1) = -1 for the odd ports
    r = reference_signals.sequence(
        reference_signals.shared_channel_init(slot, symbol, n_id, n_scid), 6, 6 * crb)
    values = {}
    for n in range(3):
        for k_prime in range(2):
            weight = -1 if port % 2 and k_prime else 1
            values[4 * n + 2 * k_prime + delta] = weight * r[2 * n + k_prime]
    return values


def data_subcarriers(groups_without_data):
    """Subcarriers of a resource block that carry PUSCH in a DM-RS symbol."""
    return [k for k in range(12) if k % 2 >= groups_without_data]


def carrier_index(crb, carrier_start):
    """First subcarrier of a common resource block in the resource grid of the carrier."""
    return 12 * (crb - carrier_start)
