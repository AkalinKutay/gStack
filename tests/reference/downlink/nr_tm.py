"""NR-FR1-TM waveforms for 30 kHz TDD, TS 38.141-1 V17.20.0 clause 4.9.2.

Choices the clause leaves open: the PN sequence runs over the downlink symbols only and separately for
every user. The ratio of PDSCH EPRE to DM-RS EPRE of 0 dB (Table 4.9.2.2-3) means one DM-RS CDM group
without data (TS 38.214 Table 4.1-1), so the odd subcarriers of the DM-RS symbols carry data.
"""

import decimal

import numpy as np

from common import decibel
from downlink import pdcch, pdsch
from downlink.grid import SlotGrid

N_ID_CELL = 1
SLOTS_PER_FRAME = 20
DL_SYMBOLS = [14] * 7 + [6] + [0] * 2  # Table 4.9.2.2-1: 7 downlink slots, 6 symbols, 5 ms

QPSK, QAM16, QAM64, QAM256 = 2, 4, 6, 8

# model: (measured share x, their level in dB, their modulation); clauses 4.9.2.2.2, .7 and .8
_BALANCED = {"1.2": ("0.4", 3, QPSK), "3.2": ("0.6", -3, QAM16), "3.3": ("0.5", -6, QPSK)}
_FULL = {"1.1": QPSK, "3.1": QAM64, "3.1a": QAM256}
_SINGLE = {"2": QAM64, "2a": QAM256}
MODELS = ("1.1", "1.2", "2", "2a", "3.1", "3.1a", "3.2", "3.3")


def pn23(length):
    """ITU-T O.150 (05/96) clause 5.6: stages 18 and 23 are fed back; the test signal is the inverted
    output of the register. The register starts with all ones."""
    register, output = 2**23 - 1, []  # bit i is stage i + 1
    for _ in range(length):
        last = register >> 22 & 1
        output.append(1 - last)
        register = (register << 1 | (register >> 17 & 1) ^ last) & 2**23 - 1
    return np.array(output, dtype=np.uint8)


def balanced_groups(model, n_rb):
    """RBG numbers with the changed level, their size P and the RBGs of PRB 3 .. n_rb-1."""
    share, _, _ = _BALANCED[model]
    groups = [[3 + v for v in group] for group in pdsch.resource_block_groups(3, n_rb - 3)]
    p = max(len(group) for group in groups)
    inner = (n_rb - 3 + 3 % p - p) // p
    count = min(int(decimal.Decimal(share) * (n_rb - 3) // p), (inner - inner % 2) // 2 + 1)
    chosen = [(n_rb - 3 + 3 % p) // p - 1] + [2 * i + 1 for i in range(count - 1)]
    return sorted(chosen), p, groups


def users(model, n_rb, slot):
    """[(n_RNTI, PRBs, Q_m, power ratio to the PDCCH, first symbol)] of a downlink slot."""
    if model in _SINGLE:
        prb = (0, n_rb // 2, n_rb - 1)[slot % 3]
        return [(2, [prb], _SINGLE[model], decimal.Decimal(1), 2)]
    if model in _FULL:
        qm = _FULL[model]
        return [(0, list(range(3, n_rb)), qm, decimal.Decimal(1), 0),
                (2, [0, 1, 2], qm, decimal.Decimal(1), 2)]
    _, level, qm = _BALANCED[model]
    chosen, p, groups = balanced_groups(model, n_rb)
    changed = [prb for index in chosen for prb in groups[index]]
    others = [prb for index, group in enumerate(groups) if index not in chosen for prb in group]
    ratio = decibel.power_ratio(level)
    rest = (n_rb - 3 - ratio * p * len(chosen)) / (n_rb - 3 - p * len(chosen))
    # Table 4.9.2.3.2-1: the measured PRBs belong to user 1 except in TM1.2, where the boosted ones
    # belong to user 0.
    first, second = ((0, 1) if model == "1.2" else (1, 0))
    return sorted([(first, changed, qm, ratio, 0), (second, others, QPSK, rest, 0),
                   (2, [0, 1, 2], QPSK, decimal.Decimal(1), 2)])


def frame(model, n_rb, slots=range(SLOTS_PER_FRAME)):
    """Yields (slot, grid, PDCCH bits, [(user, bits before scrambling)]) for the downlink slots among
    slots; the PN sequences run over the whole frame in any case."""
    needed, plan = {}, []
    for slot in range(SLOTS_PER_FRAME):
        symbols = DL_SYMBOLS[slot % len(DL_SYMBOLS)]
        if not symbols:
            continue
        dmrs = pdsch.dmrs_symbols(2, 1, symbols - 1)
        entries = []
        for user in users(model, n_rb, slot):
            allocation = pdsch.Allocation(user[1], 0, range(user[4], symbols), dmrs, 1)
            first = needed.get(user[0], 0)
            needed[user[0]] = first + allocation.coded_bits(user[2])
            entries.append((user, allocation, first))
        plan.append((slot, entries))
    data = {rnti: pn23(length) for rnti, length in needed.items()}
    control = pn23(pdcch.BITS_PER_CCE * len(plan))

    for index, (slot, entries) in enumerate(plan):
        if slot not in slots:
            continue
        grid = SlotGrid(n_rb)
        control_bits = control[pdcch.BITS_PER_CCE * index:pdcch.BITS_PER_CCE * (index + 1)]
        coreset = pdcch.Coreset(range(3), 0, 2, 0)
        pdcch.write(grid, coreset, 0, 1, pdcch.scrambled_bits(control_bits, 0, N_ID_CELL), slot,
                    N_ID_CELL)
        content = []
        for user, allocation, first in entries:
            rnti, _, qm, ratio, _ = user
            bits = data[rnti][first:first + allocation.coded_bits(qm)]
            pdsch.write(grid, allocation, pdsch.scrambled_bits(bits, rnti, N_ID_CELL), qm, slot, 0,
                        N_ID_CELL, 0, decibel.from_power_ratio(ratio))
            content.append((user, bits))
        yield slot, grid, control_bits, content
