"""UCI on PUSCH with UL-SCH, TS 38.212 V17.13.0 clauses 6.3.2.4 (number of coded symbols) and 6.2.7
(data and control multiplexing). One slot, no PT-RS, no CG-UCI, one priority.

G and all counters of clause 6.2.7 are multiples of N_L*Q_m, so they are kept here in resource
elements: Q' = G / (N_L*Q_m).
"""

import collections
import math
from fractions import Fraction

import numpy as np

from uplink.tables_38213 import BETA_OFFSET_CSI, BETA_OFFSET_HARQ_ACK

ALPHA = (Fraction(1, 2), Fraction(65, 100), Fraction(8, 10), Fraction(1))  # `scaling`, TS 38.331

# Owner of a resource element.
NONE, DMRS, UL_SCH, HARQ_ACK, CSI_PART1, CSI_PART2 = range(6)

Offsets = collections.namedtuple("Offsets", "ack csi1 csi2 alpha")  # table indices; alpha 0..3
Counts = collections.namedtuple("Counts", "ack reserved csi1 csi2")
# rate_matched: owner after step 4; final: after HARQ-ACK of step 5 has overwritten its elements.
# order[l][k]: position of the element in the symbol sequence of its final owner, else -1;
# ul_sch: number of elements of the UL-SCH sequence, overwritten ones included.
Map = collections.namedtuple("Map", "rate_matched final order ul_sch reserved")


def crc_bits(size):
    """L of clause 6.3.2.4.1; 0 for the small block codes of clause 6.3.2.4.2."""
    return 0 if size <= 11 else 6 if size <= 19 else 11


def first_symbol_after_dmrs(dmrs, first, count):
    """First symbol after the first run of consecutive DM-RS symbols in first .. first+count-1."""
    symbol = next(l for l in range(first, first + count) if l in dmrs)
    while symbol in dmrs:
        symbol += 1
    return symbol


def coded_symbols(sizes, offsets, uci_elements, dmrs, code_block_bits):
    """Q' of every part. sizes: (O_ACK, O_CSI-1, O_CSI-2); uci_elements: M_sc^UCI(l);
    code_block_bits: sum of K_r, filler bits included (clause 5.2.2 sets K_r = K)."""
    o_ack, o_csi1, o_csi2 = sizes
    total, alpha = sum(uci_elements), ALPHA[offsets.alpha]
    start = first_symbol_after_dmrs(dmrs, 0, len(uci_elements))

    def wanted(size, beta):
        return math.ceil((size + crc_bits(size)) * Fraction(beta) * total / code_block_bits)

    def harq_ack(size):
        return min(wanted(size, BETA_OFFSET_HARQ_ACK[offsets.ack]),
                   math.ceil(alpha * sum(uci_elements[start:])))

    ack = harq_ack(o_ack) if o_ack else 0
    # Clause 6.2.7 step 1 reserves elements for 0, 1 and 2 bits alike.
    reserved = harq_ack(2) if o_ack <= 2 else 0
    csi1 = csi2 = 0
    if o_csi1:
        csi1 = min(wanted(o_csi1, BETA_OFFSET_CSI[offsets.csi1]),
                   math.ceil(alpha * total) - (reserved if o_ack <= 2 else ack))
    if o_csi2:
        csi2 = min(wanted(o_csi2, BETA_OFFSET_CSI[offsets.csi2]),
                   math.ceil(alpha * total) - (0 if o_ack <= 2 else ack) - csi1)
    if min(csi1, csi2) < 0:
        raise ValueError("no resource elements left for CSI")
    return Counts(ack, reserved, csi1, csi2)


def _spread(available, remaining):
    """(d, m_count^RE) for `remaining` elements of one symbol with `available` candidates."""
    if remaining >= available:
        return 1, available
    return available // remaining, remaining


def multiplex(ul_sch_elements, uci_elements, dmrs, hops, o_ack, counts):
    """Steps 1 to 5 of clause 6.2.7.

    ul_sch_elements, uci_elements: Phi_l as lists of subcarriers k for every PUSCH symbol l;
    dmrs: PUSCH symbols with DM-RS; hops: number of symbols of every hop.
    """
    symbols = len(ul_sch_elements)
    width = 1 + max(max(row, default=0) for row in ul_sch_elements)
    phi_data = [list(row) for row in ul_sch_elements]  # Phi-bar^UL-SCH
    phi_uci = [list(row) for row in uci_elements]      # Phi-bar^UCI
    phi_reserved = [[] for _ in range(symbols)]        # Phi-bar^rvd
    starts = [sum(hops[:i]) for i in range(len(hops))]
    l_ack = [first_symbol_after_dmrs(dmrs, first, count) for first, count in zip(starts, hops)]
    l_csi = [next(l for l in range(first, first + count) if l not in dmrs)
             for first, count in zip(starts, hops)]
    owner = np.full((symbols, width), NONE, dtype=np.uint8)
    order = np.full((symbols, width), -1, dtype=np.int32)

    def per_hop(count):
        return [count // 2, count - count // 2] if len(hops) == 2 else [count]

    def place(count, first, candidates, take):
        for part, l in zip(per_hop(count), first):
            placed = 0
            while placed < part:
                available = candidates(l)
                if available:
                    d, elements = _spread(len(available), part - placed)
                    take(l, [available[j * d] for j in range(elements)])
                    placed += elements
                l += 1

    def assign(kind, counter):
        def take(l, chosen):
            for k in chosen:
                owner[l, k], order[l, k] = kind, next(counter)
            taken = set(chosen)
            phi_uci[l] = [k for k in phi_uci[l] if k not in taken]
            phi_data[l] = [k for k in phi_data[l] if k not in taken]
        return take

    def counter():
        return iter(range(symbols * width))

    # Step 1
    if o_ack <= 2:
        place(counts.reserved, l_ack, lambda l: phi_uci[l],
              lambda l, chosen: phi_reserved[l].extend(chosen))
    # Step 2
    if o_ack > 2:
        place(counts.ack, l_ack, lambda l: phi_uci[l], assign(HARQ_ACK, counter()))
    # Step 3; part 2 may use the reserved elements
    if counts.csi1:
        reserved = [set(row) for row in phi_reserved]
        place(counts.csi1, l_csi, lambda l: [k for k in phi_uci[l] if k not in reserved[l]],
              assign(CSI_PART1, counter()))
    if counts.csi2:
        place(counts.csi2, l_csi, lambda l: phi_uci[l], assign(CSI_PART2, counter()))
    # Step 4
    ul_sch = 0
    for l in range(symbols):
        for k in phi_data[l]:
            owner[l, k], order[l, k] = UL_SCH, ul_sch
            ul_sch += 1
    rate_matched = owner.copy()
    # Step 5
    if 0 < o_ack <= 2:
        numbers = counter()

        def overwrite(l, chosen):
            for k in chosen:
                owner[l, k], order[l, k] = HARQ_ACK, next(numbers)

        place(counts.ack, l_ack, lambda l: phi_reserved[l], overwrite)
    return Map(rate_matched, owner, order, ul_sch, phi_reserved)


def sequence(ul_sch_elements, placement, streams, bits_per_element):
    """Step 6: g_0 .. g_(G-1); streams maps an owner to its coded bits."""
    output = []
    for l, elements in enumerate(ul_sch_elements):
        for k in elements:
            first = int(placement.order[l, k]) * bits_per_element
            output.append(streams[int(placement.final[l, k])][first:first + bits_per_element])
    return np.concatenate(output)
