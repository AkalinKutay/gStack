"""PDSCH with one layer, DM-RS type 1, port 1000, single-symbol DM-RS.

TS 38.211 V17.11.0 clauses 7.3.1 and 7.4.1.1; TS 38.214 V17.16.0 clauses 4.1, 5.1.2.2 and 5.1.4.
"""

import numpy as np

from common import decibel
from coding import shared_channel
from ofdm import modulation
from sequences import gold, reference_signals

# Table 7.4.1.1.2-3, mapping type A: l_d -> additional positions for pos0, pos1, pos2, pos3. The
# first position is l_0; l_1 = 11 without LTE CRS rate matching.
_NONE = ((), (), (), ())
DMRS_ADDITIONAL = {
    3: _NONE, 4: _NONE, 5: _NONE, 6: _NONE, 7: _NONE,
    8: ((), (7,), (7,), (7,)),
    9: ((), (7,), (7,), (7,)),
    10: ((), (9,), (6, 9), (6, 9)),
    11: ((), (9,), (6, 9), (6, 9)),
    12: ((), (9,), (6, 9), (5, 8, 11)),
    13: ((), (11,), (7, 11), (5, 8, 11)),
    14: ((), (11,), (7, 11), (5, 8, 11)),
}

# Table 5.1.2.2.1-1, configuration 1: (largest bandwidth part, P).
RBG_SIZES = ((36, 2), (72, 4), (144, 8), (275, 16))


def dmrs_symbols(l0, additional_position, last_symbol):
    """Mapping type A: positions count from the start of the slot, l_d = last_symbol + 1."""
    return [l0, *DMRS_ADDITIONAL[last_symbol + 1][additional_position]]


def resource_block_groups(bwp_start, bwp_size):
    """The RBGs of clause 5.1.2.2.1 as lists of VRBs of the bandwidth part."""
    p = next(size for limit, size in RBG_SIZES if bwp_size <= limit)
    groups, first = [], 0
    while first < bwp_size:
        after = min(bwp_size, first + p - (bwp_start + first) % p)
        groups.append(list(range(first, after)))
        first = after
    return groups


def _bundles(size, offset, length):
    """Sizes of the bundles of `size` blocks whose first block sits at `offset` modulo length."""
    count = -(-(size + offset % length) // length)
    sizes = [length] * count
    sizes[0] = length - offset % length
    remainder = (size + offset) % length
    if remainder:
        sizes[-1] = remainder
    if count == 1:
        sizes = [size]
    return sizes


def vrb_to_prb(context, interleaved, bwp_start, bwp_size, bundle_size=2, coreset_start=0,
               n_init=0):
    """PRB of the bandwidth part for every VRB, clause 7.3.1.6.

    context: "dedicated", or DCI format 1_0 in a common search space: "type0_css" (SI-RNTI in the
    Type0-PDCCH search space of CORESET 0) or "css" (any other). coreset_start is the lowest PRB of the
    CORESET with the DCI, n_init the size of CORESET 0 or of the initial bandwidth part.
    The bundle sizes and the last-bundle rule of the dedicated case are missing from the V17.11.0 PDF;
    taken from V15.8.0.
    """
    common = context != "dedicated"
    size, shift = (n_init, coreset_start) if common else (bwp_size, 0)
    if not interleaved:
        return [n + shift for n in range(size)]
    if context == "type0_css":
        sizes = _bundles(size, 0, 2)
    elif context == "css":
        sizes = _bundles(size, bwp_start + coreset_start, 2)
    else:
        sizes = _bundles(size, bwp_start, bundle_size)

    starts = [sum(sizes[:i]) for i in range(len(sizes))]
    count = len(sizes)
    columns = count // 2
    result = []
    for j in range(count):
        target = count - 1 if j == count - 1 else j % 2 * columns + j // 2
        if sizes[target] != sizes[j]:
            raise ValueError("bundles of different size are mapped to each other")
        result += [shift + starts[target] + i for i in range(sizes[j])]
    return result


def scrambled_bits(g, rnti, n_id):
    return g ^ gold.sequence(rnti * 2**15 + n_id, len(g))  # q = 0


class Allocation:
    """Resource elements of one PDSCH.

    prbs: PRBs of the bandwidth part in the order of the assigned VRBs.
    blocked: set of (CRB, symbol, subcarrier) not available for PDSCH (clause 5.1.4).
    """

    def __init__(self, prbs, bwp_start, symbols, dmrs, cdm_groups_without_data, blocked=frozenset()):
        self.crbs = [bwp_start + prb for prb in prbs]
        self.dmrs, self.cdm_groups_without_data = list(dmrs), cdm_groups_without_data
        self.data = []
        for l in symbols:
            if l not in self.dmrs:
                usable = range(12)
            else:  # type 1: CDM group 0 on the even, group 1 on the odd subcarriers
                usable = range(1, 12, 2) if cdm_groups_without_data == 1 else ()
            self.data += [(crb, l, k) for crb in self.crbs for k in usable
                          if (crb, l, k) not in blocked]
        for crb in self.crbs:
            for l in self.dmrs:
                if any((crb, l, k) in blocked for k in range(0, 12, 2)):
                    raise ValueError("DM-RS overlap elements that are not available")

    def coded_bits(self, qm):
        return len(self.data) * qm


def ssb_elements(crbs, first_symbol):
    """PRBs with a part of the SS/PBCH block are unavailable in its four symbols."""
    return {(crb, l, k) for crb in crbs for l in range(first_symbol, first_symbol + 4)
            for k in range(12)}


def reserved_elements(patterns):
    """patterns: (first CRB, number of RBs, symbol mask, subcarrier mask), bit i = symbol or RE i."""
    return {(crb, l, k) for first, count, symbol_mask, re_mask in patterns
            for crb in range(first, first + count)
            for l in range(14) if symbol_mask >> l & 1 for k in range(12) if re_mask >> k & 1}


def write(grid, allocation, bits, qm, slot, reference_crb, dmrs_id, n_scid, power_db=0.0):
    """Maps scrambled bits and DM-RS."""
    amplitude = decibel.amplitude(power_db)
    symbols = modulation.modulate(bits, qm) * amplitude
    if len(symbols) != len(allocation.data):
        raise ValueError("the bits do not fill the allocation")
    by_symbol = {}
    for (crb, l, k), value in zip(allocation.data, symbols):
        columns, values = by_symbol.setdefault(l, ([], []))
        columns.append(grid.column(crb, k))
        values.append(value)
    for l, (columns, values) in by_symbol.items():
        grid.put(l, columns, values)

    # beta_DMRS, Table 4.1-1: 0 dB for one and -3 dB for two CDM groups without data
    boost = decibel.amplitude(3.0) if allocation.cdm_groups_without_data == 2 else 1.0
    for l in allocation.dmrs:
        c_init = reference_signals.shared_channel_init(slot, l, dmrs_id, n_scid)
        r = reference_signals.sequence(c_init, 6 * (max(allocation.crbs) - reference_crb + 1))
        for crb in allocation.crbs:
            first = 6 * (crb - reference_crb)  # k = 4n + 2k', m = 2n + k'
            grid.put(l, [grid.column(crb, k) for k in range(0, 12, 2)],
                     r[first:first + 6] * (boost * amplitude))


def encode(tb, rate, qm, g, rv, tbs_lbrm):
    """(plan, N_cb, E_r, coded bits before scrambling)."""
    plan, n_cb, lengths, output = shared_channel.encode(tb, rate, qm, 1, g, (rv,), tbs_lbrm)
    return plan, n_cb, lengths, output[rv]
