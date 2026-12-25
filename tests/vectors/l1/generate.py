#!/usr/bin/env python3
"""Vectors for the common tests of the L1 back ends (tests/phy/backend, docs/phy.md 8.2).

Only what the files of the other directories lack: slots in which several channels meet, cells whose
MIB describes them, all redundancy versions of one transport block. The signals come from the models
of tests/reference; the functions that lay out a case are those of its generators, so that the fields
have the same names and meanings as in downlink/*.vec and uplink/*.vec.
"""

import pathlib
import sys

import numpy as np

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[2] / "reference"))

from coding import crc, ldpc, ldpc_rate_match, segmentation, shared_channel
from coding.frc_38104 import FRC
from coding.tables_38212 import LIFTING_SIZES
from common import driver, stimulus
from common.vecfile import Bits, VectorFile
from decoders import simulate
from downlink import csi_rs, ssb
from downlink import generate as dl
from downlink.grid import SYMBOLS, SlotGrid
from uplink import generate as ul
from uplink import dmrs, pucch, pusch, scrambling, uci_multiplexing


# --- Downlink --------------------------------------------------------------------------------


class Slot:
    """Stands in for the vector file in the generators of tests/reference/downlink: keeps the fields
    of every channel and adds up the grids."""

    def __init__(self, out, name, n_rb, sfn, slot):
        self.out, self.name, self.sfn, self.slot = out, name, sfn, slot
        self.grid = np.zeros((SYMBOLS, 12 * n_rb), dtype=np.complex64)

    def add(self, name, **fields):
        values, first = fields.pop("grid"), fields.pop("first_symbol")
        self.put(values, first)
        self.out.add(f"{self.name}/{name}", **fields)

    def put(self, values, first):
        part = self.grid[first:first + len(values)]
        if ((part != 0) & (values != 0)).any():
            raise AssertionError(f"{self.name}: two signals on one element")
        part += values

    def close(self):
        self.out.add(f"{self.name}/grid", sfn=self.sfn, slot=self.slot, grid=self.grid)


class Cell:
    """A cell of docs/phy.md 1.3 with offsetToCarrier 0: center, SSB and CORESET 0 agree."""

    def __init__(self, out, name, n_rb, center, gscn, coreset0, n_id, block_index=0):
        self.out, self.name, self.n_rb, self.n_id = out, name, n_rb, n_id
        self.block_index = block_index
        point_a = center - 12 * n_rb
        ssb_arfcn = 600000 + 96 * (gscn - 7499)
        distance = ssb_arfcn - 240 - point_a
        self.point_a_rb, self.k_ssb = 2 * (distance // 24), distance % 24
        self.coreset0_rb = distance // 24 - (12 + 2 * (coreset0 - 10))  # TS 38.213 Table 13-4
        # TS 38.331 V17.18.0 6.2.1, 6.2.2: CHOICE, systemFrameNumber (left to L1), scs30or120,
        # ssb-SubcarrierOffset, pos2, controlResourceSetZero, searchSpaceZero, notBarred, allowed,
        # spare. The second MIB has another searchSpaceZero.
        self.mib = [1 << 16 | self.k_ssb % 16 << 12 | coreset0 << 7 | zero << 3 | 1 << 2
                    for zero in (0, 4)]
        out.add(f"{name}/cell", n_id=n_id, n_rb=n_rb, center_arfcn=center, point_a_arfcn=point_a,
                ssb_arfcn=ssb_arfcn, offset_to_point_a=self.point_a_rb, k_ssb=self.k_ssb,
                block_index=block_index, mib=self.mib[0], other_mib=self.mib[1])

    def ssb_grid(self, sfn, mib=0):
        bits = np.array([self.mib[mib] >> i & 1 for i in range(23, -1, -1)], dtype=np.uint8)
        c = ssb.information_bits(bits, sfn, 0, self.k_ssb, self.n_id)
        grid = SlotGrid(self.n_rb)
        ssb.place(grid, ssb.block(c, self.n_id, self.block_index), self.block_index, self.point_a_rb,
                  self.k_ssb)
        return dl.grid_fields(grid)

    def add_ssb(self, sfn, mib):
        """What L1 sends without a message."""
        self.out.add(f"{self.name}/ssb_sfn{sfn}", sfn=sfn, slot=0, mib=self.mib[mib],
                     **self.ssb_grid(sfn, mib))

    def slot(self, sfn, slot):
        return Slot(self.out, f"{self.name}/slot{slot}", self.n_rb, sfn, slot)

    # docs/phy.md 2.4: symbols 4 and 8 of slots 11 and 12 with the TRS (row 1), symbol 12 of slot 11
    # with the CSI-RS for the CQI (row 2); the zero-power resource in subcarriers 4 to 7 is a gap.
    PERIODIC = ((11, 4, 1, 3), (11, 8, 1, 3), (11, 12, 2, 1), (12, 4, 1, 3), (12, 8, 1, 3))

    def periodic(self, slot):
        for of_slot, symbol, row, density in self.PERIODIC:
            if of_slot == slot:
                grid = SlotGrid(self.n_rb)
                csi_rs.write(grid, csi_rs.elements(row, 1, density, 0, self.n_rb), slot, symbol,
                             self.n_id)
                yield symbol, dl.grid_fields(grid)

    def add_periodic(self):
        for slot in (11, 12):
            for symbol, fields in self.periodic(slot):
                self.out.add(f"{self.name}/periodic/slot{slot}_l{symbol}", slot=slot, **fields)

    def reserved(self, slot):
        """The same resources as ReservedRe: (first CRB, RBs, symbol mask, subcarrier mask)."""
        trs = [(0, self.n_rb, 1 << 4 | 1 << 8, 0b000100010001)]
        cqi = [(0, self.n_rb, 1 << 12, 1 << 0), (0, self.n_rb, 1 << 12, 0b000011110000)]
        return trs + cqi if slot == 11 else trs


def candidate(size, rnti, n_id, cce, level, power_db=0.0):
    return size, rnti, 0, n_id, cce, level, power_db


def build_downlink():
    out = VectorFile(
        "Downlink slots of whole cells. <cell>/cell: numbers of docs/phy.md 1.3; mib: the 24-bit "
        "message as a number, systemFrameNumber 0. <cell>/slotN/grid: all signals of the slot, "
        "grid[l][k] with k from the lowest subcarrier of the carrier; the other cases of the slot "
        "are its channels: pdcchI and ulI (UL grants) as in downlink/pdcch.vec, pdschI as in "
        "downlink/pdsch.vec, all without grid. <cell>/ssb_sfnN and <cell>/periodic/*: what L1 sends "
        "without a message, one signal each; grid and first_symbol as in downlink/*.vec. pdcch/*: as "
        "in downlink/pdcch.vec.")

    # 20 MHz, GSCN 7839: the SSB fills CRB 16 to 35.
    cell = Cell(out, "20mhz", 51, 632628, 7839, 11, 41)
    own = {"bwp": (0, 51), "groups": [1] * 8, "symbols": (0, 2), "dmrs_id": 41}
    band = {"carrier": (51, 0), "bwp": (0, 51)}

    slot = cell.slot(1022, 0)
    fields = cell.ssb_grid(1022)
    slot.put(fields["grid"], fields["first_symbol"])
    dl.add_pdcch(slot, "pdcch0", (51, 0), slot=0, **own,
                 candidates=[candidate(44, 0x4601, 41, 0, 4), candidate(44, 0x4602, 41, 4, 4)])
    dl.add_pdsch(slot, "pdsch0", **band, slot=0, rnti=0x4601, vrbs=range(36, 51), symbols=(2, 12),
                 mcs=(772, 6), data_id=41, dmrs_id=41)
    dl.add_pdsch(slot, "pdsch1", **band, slot=0, rnti=0x4602, vrbs=range(16), symbols=(2, 12),
                 mcs=(308, 2), data_id=41, dmrs_id=41, n_scid=1, power_db=3.0)
    slot.close()

    # As many PDSCHs as a message holds.
    slot = cell.slot(1022, 1)
    dl.add_pdcch(slot, "pdcch0", (51, 0), slot=1, **own,
                 candidates=[candidate(44, 0x4610 + i, 41, 2 * i, 2, (-3.0, 0.0, 3.0)[i % 3])
                             for i in range(5)])
    dl.add_pdcch(slot, "ul0", (51, 0), slot=1, **own,
                 candidates=[candidate(40, 0x4610, 41, 10, 1), candidate(40, 0x4611, 41, 12, 4)])
    for i, mcs in enumerate(((120, 2), (449, 2), (378, 4), (616, 4), (567, 6), (873, 6), (754, 8),
                             (948, 8))):
        dl.add_pdsch(slot, f"pdsch{i}", **band, slot=1, rnti=0x4610 + i,
                     vrbs=range(6 * i, 6 * i + 6), symbols=(2, 12), position=i % 4,
                     cdm=1 + i % 2, mcs=mcs, data_id=100 * i, dmrs_id=65535 - i, n_scid=i // 4,
                     power_db=(0.0, -3.0, 1.5)[i % 3])
    slot.close()

    # Six downlink symbols.
    slot = cell.slot(1022, 7)
    dl.add_pdcch(slot, "pdcch0", (51, 0), slot=7, **own, candidates=[candidate(44, 0x4601, 41, 8, 8)])
    dl.add_pdsch(slot, "pdsch0", **band, slot=7, rnti=0x4601, vrbs=range(51), symbols=(2, 4),
                 position=0, mcs=(682.5, 8), data_id=41, dmrs_id=41)
    slot.close()

    # SIB1, scheduled from CORESET 0.
    slot = cell.slot(1022, 10)
    dl.add_pdcch(slot, "pdcch0", (51, 0), bwp=(cell.coreset0_rb, 48), symbols=(0, 1),
                 mapping=(6, 2, 41), coreset0=True, slot=10, dmrs_id=41,
                 candidates=[candidate(39, 0xFFFF, 41, 0, 8)])
    dl.add_pdsch(slot, "pdsch0", **band, slot=10, rnti=0xFFFF, vrbs=range(24), symbols=(2, 12),
                 position=2, mcs=(251, 2), qm_lbrm=6, context="type0_css", interleaved=True,
                 coreset_start=cell.coreset0_rb, n_init=48, data_id=41, dmrs_id=41)
    slot.close()

    # Around the periodic CSI-RS; then with the VRBs of a bitmap.
    for number, vrbs in ((11, range(51)), (12, [*range(4), *range(12, 20), *range(40, 51)])):
        slot = cell.slot(1022, number)
        for symbol, fields in cell.periodic(number):
            slot.put(fields["grid"], symbol)
        dl.add_pdcch(slot, "pdcch0", (51, 0), slot=number, **own,
                     candidates=[candidate(44, 0x4601, 41, 0, 2)])
        dl.add_pdcch(slot, "ul0", (51, 0), slot=number, **own,
                     candidates=[candidate(40, 0x4602, 41, 4, 4)])
        dl.add_pdsch(slot, "pdsch0", **band, slot=number, rnti=0x4601, vrbs=vrbs, symbols=(2, 12),
                     mcs=(948, 8), data_id=41, dmrs_id=41, reserved=cell.reserved(number))
        slot.close()
    for sfn, mib in ((1022, 0), (0, 0), (2, 1), (4, 1), (6, 1)):
        cell.add_ssb(sfn, mib)
    cell.add_periodic()

    # 40 MHz, GSCN 7923: the SSB touches CRB 72 to 92.
    cell = Cell(out, "40mhz", 106, 640000, 7923, 12, 1007)
    band = {"carrier": (106, 0), "bwp": (0, 106)}
    slot = cell.slot(1022, 0)
    fields = cell.ssb_grid(1022)
    slot.put(fields["grid"], fields["first_symbol"])
    dl.add_pdsch(slot, "pdsch0", **band, slot=0, rnti=0x4601, vrbs=range(72), symbols=(1, 13),
                 mcs=(948, 8), data_id=1007, dmrs_id=1007)
    dl.add_pdsch(slot, "pdsch1", **band, slot=0, rnti=0x4602, vrbs=range(93, 106), symbols=(1, 13),
                 mcs=(434, 4), data_id=1007, dmrs_id=1007)
    slot.close()
    # One transport block of the largest size, sent twice.
    for number, rv in ((5, 0), (6, 2)):
        slot = cell.slot(1022, number)
        dl.add_pdcch(slot, "pdcch0", (106, 0), bwp=(0, 106), groups=[1] * 16, symbols=(0, 1),
                     slot=number, dmrs_id=1007, candidates=[candidate(140, 0x4601, 1007, 0, 16)])
        dl.add_pdsch(slot, "pdsch0", **band, slot=number, rnti=0x4601, vrbs=range(106),
                     symbols=(1, 13), mcs=(948, 8), rv=rv, data_id=1007, dmrs_id=1007)
        slot.close()
    slot = cell.slot(1022, 11)
    for symbol, fields in cell.periodic(11):
        slot.put(fields["grid"], symbol)
    dl.add_pdsch(slot, "pdsch0", **band, slot=11, rnti=0x4601, vrbs=range(106), symbols=(1, 13),
                 mcs=(873, 6), interleaved=True, bundle=4, data_id=1007, dmrs_id=1007,
                 reserved=cell.reserved(11))
    slot.close()
    cell.add_ssb(0, 0)
    cell.add_periodic()

    # An SSB in symbols 8 to 11 leaves the DM-RS of a PDSCH in its resource blocks free.
    cell = Cell(out, "20mhz_ssb1", 51, 640000, 7915, 10, 300, block_index=1)
    slot = cell.slot(0, 0)
    fields = cell.ssb_grid(0)
    slot.put(fields["grid"], fields["first_symbol"])
    dl.add_pdsch(slot, "pdsch0", carrier=(51, 0), bwp=(0, 51), slot=0, rnti=0x4601, vrbs=range(51),
                 symbols=(2, 12), position=0, mcs=(490, 4), data_id=300, dmrs_id=300,
                 block=(cell.point_a_rb, cell.k_ssb, 1))
    slot.close()

    # The CORESET of three symbols in downlink/pdcch.vec has another identity for its DM-RS.
    for name, mapping in (("three_symbols", None), ("three_symbols_interleaved", (3, 2, 41))):
        dl.add_pdcch(out, f"pdcch/{name}", (51, 0), bwp=(0, 51), groups=[1] * 8, symbols=(0, 3),
                     mapping=mapping, slot=1, dmrs_id=41,
                     candidates=[candidate(44, 0x4601, 41, 4, 4), candidate(40, 0x4602, 41, 0, 2)])
    return out


# --- Uplink ----------------------------------------------------------------------------------

UPLINK_SLOTS = (8, 9, 18, 19)


def reference_elements(g, slot, symbols):
    """The DM-RS of a PUSCH in the given slot, as they follow in the grid."""
    return np.array([dmrs.amplitude(g.cdm_groups_without_data) * value
                     for l in range(SYMBOLS) if symbols >> l & 1 for n in g.prb[0]
                     for _, value in sorted(dmrs.resource_block(
                         slot, l, g.bwp_start + n, g.dmrs_port, g.dmrs_scrambling_id,
                         g.n_scid).items())])


def encode_with_wrong_crc(tb, g, size):
    """Redundancy version 0 of a TB whose own CRC is wrong, while that of every code block holds."""
    b = crc.attach(tb, segmentation.transport_block_crc(len(tb)))
    b[len(tb):] ^= 1
    plan, blocks = segmentation.segment(b, segmentation.base_graph(len(tb), g.rate))
    coded = [ldpc.encode(plan.base_graph, plan.z, block) for block in blocks]
    lengths = ldpc_rate_match.output_lengths(size, 1, g.qm, plan.blocks)
    return np.concatenate([
        ldpc_rate_match.rate_match(d, null, plan.base_graph, plan.z, len(d), 0, e, g.qm)[0]
        for (d, null), e in zip(coded, lengths)])


def add_reference_channel(out, name, row, carrier, **grant):
    first, count = grant.pop("prb", (0, carrier))
    g = ul.grant(ul.block(first, count), row["qm"], row["rate_x1024"], carrier_prb=carrier,
                 slot=UPLINK_SLOTS[0], data_scrambling_id=0,
                 **{"n_scid": 0, "dmrs_scrambling_id": 0, **grant})
    tb = stimulus.bits(f"l1/harq/{name}", row["payload"])
    t = pusch.transmit(g, tb)
    # Without UCI nothing but the rate matching depends on rv, and only the DM-RS on the slot.
    coded = shared_channel.encode(tb, g.rate, g.qm, 1, len(t.g), range(4), None)[3]
    sent = [scrambling.scramble(coded[rv], g.rnti, g.data_scrambling_id) for rv in range(4)]
    pilots = [reference_elements(g, slot, t.dmrs_mask) for slot in UPLINK_SLOTS]
    if not (np.array_equal(sent[0], t.scrambled)
            and np.array_equal(pilots[0], t.grid[t.owners == uci_multiplexing.DMRS])):
        raise AssertionError(f"{name}: not what the transmitter sends")
    wrong = {}
    if t.plan.blocks > 1:
        wrong["scrambled_wrong_crc"] = Bits(scrambling.scramble(
            encode_with_wrong_crc(tb, g, len(t.g)), g.rnti, g.data_scrambling_id))
    out.add(f"harq/{name}", rnti=g.rnti, carrier_n_rb=carrier, offset_to_carrier=0, bwp_start=0,
            prb=np.array(g.prb, dtype=np.uint16), start_symbol=0, n_symbols=14,
            dmrs_symbol_mask=t.dmrs_mask, dmrs_scrambling_id=g.dmrs_scrambling_id, n_scid=g.n_scid,
            dmrs_port=0, n_cdm_groups_no_data=2, data_scrambling_id=0, qam_order=g.qm,
            rate_x1024=float(row["rate_x1024"]), tbs_lbrm=0, base_graph=t.plan.base_graph,
            code_blocks=t.plan.blocks, slots=np.array(UPLINK_SLOTS, dtype=np.uint8),
            tb=Bits(tb), scrambled=Bits(np.array(sent)), **wrong, dmrs=ul.cf32(np.array(pilots)))


def add_uci(out, qm, rate_x1024, sizes, beta_ack=13):
    """One or two bits in every part, on so many elements that L1 can tell them from noise: 48 bits
    without the placeholders (docs/phy.md 3.4)."""
    g = ul.grant(ul.block(6, 5), qm, rate_x1024,
                 offsets=uci_multiplexing.Offsets(beta_ack, 18, 18, 3))
    counts = ul.mapping_counts(g, sizes)[-1]
    if any(size and 2 * count < 48 for size, count in zip(sizes, (counts.ack, *counts[2:]))):
        raise AssertionError(f"UCI {sizes} with Q_m = {qm}: too few elements")
    parts = [f"{part}{size}" for part, size in zip(("ack", "csi", "csi"), sizes) if size]
    ul.add_pusch(out, f"uci/qm{qm}/{'_'.join(parts)}", g, sizes)


def build_uplink():
    out = VectorFile(
        "Uplink signals that repeat. harq/*: the fixed reference channels of docs/phy.md 8.4 (one "
        "slot, no UCI); A4-32/stationary is the second UE of TS 38.104 V17.23.0 8.2.5. "
        "scrambled[rv]: bits before modulation, in the order of symbol, then subcarrier, around the "
        "DM-RS symbols; scrambled_wrong_crc: version 0 of the same TB with an inverted CRC24A, but "
        "with the right CRC24B in all code blocks. dmrs[i][n]: elements of the DM-RS symbols in slot "
        "slots[i], symbol after symbol, every second subcarrier from the first one, beta_DMRS "
        "included. The other fields are those of uplink/pusch.vec. uci/*: as in "
        "uplink/pusch_uci.vec; f0/*, f1/*, f2/*: as in uplink/pucch.vec.")
    channels = {row["name"]: row for row in FRC}
    for name, carrier in (("A3-12", 51), ("A4-12", 51), ("A5-12", 51), ("A3-13", 106),
                          ("A4-13", 106), ("A5-13", 106), ("A9-4", 106)):
        add_reference_channel(out, name, channels[f"G-FR1-{name}"], carrier)
    # TS 38.104 V17.23.0 Table 8.2.5-1: the moving UE and the other one, side by side.
    timing = channels["G-FR1-A4-32"]
    add_reference_channel(out, "A4-32", timing, 106, prb=(0, 50), additional_position=2)
    add_reference_channel(out, "A4-32/stationary", timing, 106, prb=(50, 50), additional_position=2,
                          rnti=0x4602, dmrs_scrambling_id=1, n_scid=1)

    for qm, rate_x1024, beta in ((2, 449, 12), (4, 490, 13), (6, 567, 15), (8, 682.5, 15)):
        add_uci(out, qm, rate_x1024, (1, 0, 0), beta)
        add_uci(out, qm, rate_x1024, (2, 0, 0), beta)
    # The largest beta offset of the CSI is 20: with 64QAM and more, no code rate of TS 38.214 Table
    # 5.1.3.1-1 leaves enough elements for one or two bits.
    for qm, rate_x1024, sizes in ((2, 157, (0, 1, 0)), (2, 157, (0, 2, 0)), (2, 157, (1, 1, 0)),
                                  (2, 157, (2, 2, 1)), (4, 340, (0, 2, 0)), (4, 340, (1, 2, 2))):
        add_uci(out, qm, rate_x1024, sizes)

    # TS 38.104 V17.23.0 Table 8.3.2.1-1 for one symbol: the last one of the slot.
    for harq in ((0,), (1,)):
        ul.add_format_0(out, f"one_symbol_harq{harq[0]}", 8, 13, 1, False, 0, 0, 0, harq, False)
    # Tables 8.3.4.1.1-1 and 8.3.4.2.1-1: 4 bits in one symbol and 4 resource blocks, 22 bits in two
    # symbols and 9 blocks, as many side by side as the carrier holds.
    for slot in UPLINK_SLOTS[:2]:
        for carrier, small, large in ((51, 12, 5), (106, 24, 11)):
            for i in range(small):
                ul.add_format_2(out, f"bits4/rb{carrier}_slot{slot}_{i}", slot, 13, (4 * i,), 4,
                                (4, 0, 0), 0x4601, 0, 0)
            for i in range(large):
                ul.add_format_2(out, f"bits22/rb{carrier}_slot{slot}_{i}", slot, 12,
                                (9 * i, carrier - 9 - 9 * i), 9, (22, 0, 0), 0x4601, 0, 0)
    # The four UL symbols of a special slot, 10 to 13.
    ul.add_format_0(out, "special_slot", 7, 12, 2, True, pucch.NEITHER, 1, 4, (1, 0), True)
    ul.add_format_1(out, "special_slot", 17, 10, 4, True, pucch.NEITHER, 1, 3, 0, (1, 0))
    ul.add_format_2(out, "special_slot", 7, 12, (3, 46), 2, (4, 1, 1), 0x4601, 1, 1)
    return out


# --- LDPC ------------------------------------------------------------------------------------


def ldpc_word(label, graph, z, size, check):
    """(info, d) of a codeword with `size` information bits, the CRC included."""
    info = crc.attach(stimulus.bits(label, size - crc.length(check)), check)
    d, _ = ldpc.encode(graph, z, info)
    return info, np.asarray(d) & 1


def add_ldpc(out, name, graph, z, size, check, words, **more):
    begin = size - 2 * z
    out.add(name, base_graph=graph, z=z, filler=ldpc.GRAPHS[graph][3] * z - size,
            null_begin=begin, null_end=ldpc.GRAPHS[graph][3] * z - 2 * z,
            crc_length=crc.length(check), is_crc24a=int(check == "24A"),
            info=Bits(np.array([w[0] for w in words])), d=Bits(np.array([w[1] for w in words])),
            **more)


def build_ldpc():
    out = VectorFile(
        "LDPC codewords that end in their CRC, TS 38.212 V17.13.0 5.3.2. info[i]: K' bits, the last "
        "crc_length of them the CRC (24B, or 24A with is_crc24a, or 16); d[i]: the coded bits d_0 .. "
        "d_(N-1), of which null_begin to null_end - 1 are filler bits, here 0. sizes/*: one word for "
        "every lifting size of both base graphs, but for base graph 2 and Z = 2, whose 20 bits leave "
        "nothing behind a CRC. bler/*: words of the codes in decoders/ldpc_bler.vec; e: bits of a "
        "transmission there.")
    lifting_sizes = sorted(z for sizes in LIFTING_SIZES for z in sizes)
    for graph in (1, 2):
        for i, z in enumerate(lifting_sizes):
            k = ldpc.GRAPHS[graph][3] * z
            # Whole bytes, as for every TB (docs/phy.md 6.1); a tenth of the bits filler in some.
            size = (k - (k // 10 if i % 3 == 1 else 0)) // 8 * 8
            check = ("24B", "16", "24A")[i % 3] if size > 32 else "16"
            if size > 16:
                add_ldpc(out, f"sizes/bg{graph}_z{z}", graph, z, size, check,
                         [ldpc_word(f"l1/ldpc/bg{graph}_z{z}", graph, z, size, check)])
    for name, c in simulate.LDPC.items():
        size = ldpc.GRAPHS[c.graph][3] * c.z - c.filler
        add_ldpc(out, f"bler/{name}", c.graph, c.z, size, "24B",
                 [ldpc_word(f"l1/ldpc/{name}/{i}", c.graph, c.z, size, "24B") for i in range(4)],
                 e=c.e)
    return out


if __name__ == "__main__":
    driver.run("l1", {
        "downlink.vec": build_downlink,
        "uplink.vec": build_uplink,
        "ldpc.vec": build_ldpc,
    })
