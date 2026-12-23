"""PDCCH, TS 38.212 V17.13.0 clauses 7.3.2-7.3.4 and TS 38.211 V17.11.0 clauses 7.3.2 and 7.4.1.3."""

import numpy as np

from coding import crc, polar
from ofdm import modulation
from sequences import gold, reference_signals

DMRS_SUBCARRIERS = (1, 5, 9)
DATA_SUBCARRIERS = tuple(k for k in range(12) if k not in DMRS_SUBCARRIERS)
BITS_PER_CCE = 6 * len(DATA_SUBCARRIERS) * 2


def information_bits(payload, rnti):
    """c_0 .. c_(K-1): CRC24C over 24 ones and the payload, last 16 parity bits masked by the RNTI."""
    payload = np.asarray(payload, dtype=np.uint8)
    parity = crc.parity(np.concatenate([np.ones(24, dtype=np.uint8), payload]), "24C")
    parity[8:] ^= np.array([rnti >> i & 1 for i in range(15, -1, -1)], dtype=np.uint8)
    return np.concatenate([payload, parity])


def scrambling_init(n_rnti, n_id):
    """Clause 7.3.2.3. The formula is missing from the V17.11.0 PDF; taken from V15.8.0."""
    return (n_rnti * 2**16 + n_id) % 2**31


def scrambled_bits(coded, n_rnti, n_id):
    return coded ^ gold.sequence(scrambling_init(n_rnti, n_id), len(coded))


def coreset_crbs(bwp_start, bitmap):
    """TS 38.213 V17.14.0 clause 10.1: bit g selects CRBs 6*ceil(bwp_start/6) + 6g .. + 6g + 5."""
    first = -(-bwp_start // 6) * 6
    return [first + 6 * group + rb for group, bit in enumerate(bitmap) if bit for rb in range(6)]


class Coreset:
    """crbs in increasing order; reference_crb is the CRB with subcarrier k = 0 of the DM-RS."""

    def __init__(self, crbs, start_symbol, n_symbols, reference_crb, interleaved=False,
                 bundle_size=6, interleaver_size=2, shift=0):
        self.crbs, self.start_symbol, self.n_symbols = list(crbs), start_symbol, n_symbols
        self.reference_crb = reference_crb
        regs = len(self.crbs) * n_symbols
        self.n_cce = regs // 6
        self.bundle_size = bundle_size if interleaved else 6
        bundles = regs // self.bundle_size
        self.order = list(range(bundles))
        if interleaved:
            rows = interleaver_size
            if bundles % rows:
                raise ValueError("C of the interleaver is not an integer")
            columns = bundles // rows
            self.order = [(x % rows * columns + x // rows + shift) % bundles for x in range(bundles)]

    def regs(self, cce):
        """(CRB, symbol) of the six REGs of a CCE; REGs are numbered time first."""
        per_cce = 6 // self.bundle_size
        bundles = [self.order[per_cce * cce + i] for i in range(per_cce)]
        numbers = [bundle * self.bundle_size + i for bundle in bundles
                   for i in range(self.bundle_size)]
        return [(self.crbs[n // self.n_symbols], self.start_symbol + n % self.n_symbols)
                for n in numbers]


def write(grid, coreset, cce_index, level, bits, slot, dmrs_id, amplitude=1.0, wideband=False):
    """Maps scrambled bits and DM-RS. With wideband the DM-RS fill the whole CORESET, as for
    precoderGranularity = allContiguousRBs in a CORESET of contiguous resource blocks."""
    # TS 38.213 V17.14.0 clause 10.1: the first CCE of a candidate is a multiple of its level.
    if cce_index % level or cce_index + level > coreset.n_cce:
        raise ValueError(f"no candidate of level {level} at CCE {cce_index}")
    regs = [reg for cce in range(cce_index, cce_index + level) for reg in coreset.regs(cce)]
    everything = [(crb, coreset.start_symbol + l) for crb in coreset.crbs
                  for l in range(coreset.n_symbols)]
    symbols, position = modulation.modulate(bits, 2) * amplitude, 0
    for l in range(coreset.start_symbol, coreset.start_symbol + coreset.n_symbols):
        for crb in sorted(crb for crb, symbol in regs if symbol == l):  # first k, then l
            columns = [grid.column(crb, k) for k in DATA_SUBCARRIERS]
            grid.put(l, columns, symbols[position:position + len(columns)])
            position += len(columns)
        pilots = sorted(crb for crb, symbol in (everything if wideband else regs) if symbol == l)
        if pilots:
            c_init = reference_signals.control_channel_init(slot, l, dmrs_id)
            r = reference_signals.sequence(c_init, 3 * (pilots[-1] - coreset.reference_crb + 1))
            for crb in pilots:
                n = crb - coreset.reference_crb
                grid.put(l, [grid.column(crb, k) for k in DMRS_SUBCARRIERS],
                         r[3 * n:3 * n + 3] * amplitude)
    if position != len(symbols):
        raise ValueError("the bits do not fill the PDCCH")


def configured_coreset(coreset0, bwp_start, bwp_size, bitmap, start_symbol, n_symbols, mapping):
    """The CORESET of a PdcchPdu (docs/phy.md 6.3); mapping: (L, R, n_shift) or None if not interleaved.

    CORESET 0 is the whole bandwidth part, without a bitmap; its DM-RS count from its first resource
    block (TS 38.211 clause 7.4.1.3.2), those of every other CORESET from CRB 0.
    """
    if coreset0:
        crbs = list(range(bwp_start, bwp_start + bwp_size))
    else:
        crbs = coreset_crbs(bwp_start, bitmap)
    if crbs[-1] >= bwp_start + bwp_size:
        raise ValueError("the CORESET leaves the bandwidth part")
    return Coreset(crbs, start_symbol, n_symbols, crbs[0] if coreset0 else 0, bool(mapping),
                   *(mapping or ()))


def encode(payload, rnti, level):
    return polar.encode(information_bits(payload, rnti), BITS_PER_CCE * level, polar.DOWNLINK).f
