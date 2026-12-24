#!/usr/bin/env python3
"""Uplink vectors: PUSCH with and without UCI, UCI placement, PUCCH formats 0 to 2, PRACH."""

import pathlib
import sys
from fractions import Fraction

import numpy as np

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1]))

from coding import crc, segmentation, tbs
from coding.frc_38104 import FRC
from common import driver, stimulus
from common.vecfile import Bits, VectorFile
from sequences import zadoff_chu
from uplink import dmrs, prach, pucch, pusch, uci_multiplexing
from uplink.tables_38211 import PRACH_CONFIGURATIONS_TDD, PUCCH1_SEQUENCES
from uplink.uci_multiplexing import Offsets

C_RNTI = 0x4601


def cf32(values):
    return np.asarray(values).astype(np.complex64)


def block(first, count):
    return tuple(range(first, first + count))


# --- PUSCH -----------------------------------------------------------------------------------


def rate(x1024):
    return tbs.code_rate(x1024)


def grant(prb, qm, rate_x1024, **changes):
    settings = {"slot": 8, "rnti": C_RNTI, "data_scrambling_id": 1, "dmrs_scrambling_id": 1,
                "prb": prb if isinstance(prb[0], tuple) else (prb,), "qm": qm,
                "rate": rate(rate_x1024)}
    return pusch.Grant(**{**settings, **changes})


def transport_block_size(g):
    """TS 38.214 V17.16.0 clause 6.1.4.2 with N_oh = 0; UCI does not enter it."""
    where = pusch.allocation(g)
    per_prb = 12 * g.symbols - sum(map(len, where.ul_sch)) // len(g.prb[0])
    n_re = tbs.resource_elements(g.symbols, per_prb, 0, len(g.prb[0]))
    return tbs.transport_block_size(n_re, g.rate, g.qm, 1)


def add_pusch(out, name, g, sizes=(0, 0, 0), tb_bits=None):
    label = f"pusch/{name}"
    tb = stimulus.bits(f"{label}/tb", tb_bits or transport_block_size(g))
    uci = {part: stimulus.bits(f"{label}/{part}", size)
           for part, size in zip(("harq", "csi1", "csi2"), sizes) if size}
    t = pusch.transmit(g, tb, *(uci.get(part, ()) for part in ("harq", "csi1", "csi2")))
    if not raster_order(t.placement):
        raise AssertionError(f"{name}: the description of the file promises raster order")
    fields = {part: Bits(bits) for part, bits in uci.items()}
    for part, owner in (("harq", uci_multiplexing.HARQ_ACK), ("csi1", uci_multiplexing.CSI_PART1),
                        ("csi2", uci_multiplexing.CSI_PART2)):
        if owner in t.coded:
            fields[f"g_{part}"] = t.coded[owner].astype(np.uint8)
    out.add(name, slot=g.slot, rnti=g.rnti, carrier_n_rb=g.carrier_prb,
            offset_to_carrier=g.carrier_start, bwp_start=g.bwp_start,
            prb=np.array(g.prb, dtype=np.uint16), start_symbol=g.start_symbol, n_symbols=g.symbols,
            mapping_type_b=int(g.mapping_type == "B"), additional_position=g.additional_position,
            dmrs_type_a_position=g.type_a_position, dmrs_symbol_mask=t.dmrs_mask,
            dmrs_scrambling_id=g.dmrs_scrambling_id, n_scid=g.n_scid, dmrs_port=g.dmrs_port,
            n_cdm_groups_no_data=g.cdm_groups_without_data,
            data_scrambling_id=g.data_scrambling_id, qam_order=g.qm, rv=g.rv,
            rate_x1024=float(g.rate * 1024), tbs_lbrm=g.tbs_lbrm or 0,
            beta_offset_harq=g.offsets.ack, beta_offset_csi1=g.offsets.csi1,
            beta_offset_csi2=g.offsets.csi2, alpha_scaling=g.offsets.alpha,
            base_graph=t.plan.base_graph, code_blocks=t.plan.blocks, z=t.plan.z,
            q_harq=t.counts.ack, q_harq_reserved=t.counts.reserved, q_csi1=t.counts.csi1,
            q_csi2=t.counts.csi2, tb=Bits(tb), **fields,
            g_ul_sch=Bits(t.coded[uci_multiplexing.UL_SCH]), scrambled=Bits(t.scrambled),
            owner=t.owners, **({"owner_rate_matched": t.owners_rate_matched}
                               if 0 < sizes[0] <= 2 else {}),
            re=cf32(t.grid[t.owners > 0]))


def raster_order(placement):
    """True if every stream fills its elements in the order of l, then k."""
    return all((np.diff(placement.order[placement.final == owner]) > 0).all()
               for owner in range(uci_multiplexing.UL_SCH, uci_multiplexing.CSI_PART2 + 1))


PUSCH_DESCRIPTION = (
    "One slot of PUSCH, TS 38.212 V17.13.0 6.2 and TS 38.211 V17.11.0 6.3.1, 6.4.1.1. bwp_start "
    "and offset_to_carrier are common resource blocks; prb[hop][n] counts from bwp_start. "
    "owner[l][k] covers the carrier in slot symbol l: 0 empty, 1 DM-RS, 2 UL-SCH, 3 HARQ-ACK, 4 "
    "CSI part 1, 5 CSI part 2. re[i]: value of the i-th element that is not empty, in the order of "
    "l, then k; data with unit average power, DM-RS with beta_DMRS. Every stream fills its "
    "elements in the same order. 1 or 2 HARQ-ACK bits overwrite UL-SCH or CSI part 2; "
    "owner_rate_matched shows the owners before that. scrambled: bits before modulation. g_harq, "
    "g_csi1, g_csi2: 2 is the placeholder x and 3 is y. q_*: coded symbols (Q').")


def build_pusch():
    out = VectorFile(PUSCH_DESCRIPTION)
    channels = {row["name"]: row for row in FRC}
    for name, carrier in (("A3-12", 51), ("A4-12", 51), ("A5-12", 51), ("A3-13", 106),
                          ("A5-13", 106), ("A9-4", 106)):
        row = channels[f"G-FR1-{name}"]
        g = grant(block(0, carrier), row["qm"], row["rate_x1024"], carrier_prb=carrier, slot=8,
                  n_scid=0, dmrs_scrambling_id=0, data_scrambling_id=0)
        add_pusch(out, f"frc/{name}", g, tb_bits=row["payload"])
    add_pusch(out, "peak_20mhz_256qam", grant(block(0, 51), 8, 948, slot=9))
    add_pusch(out, "peak_40mhz_256qam", grant(block(0, 106), 8, 948, slot=9, carrier_prb=106))

    # Scheduled by the RAR or DCI format 0_0: DM-RS port 0 and pos2 or, with hopping, pos1.
    add_pusch(out, "msg3", grant(block(16, 2), 2, 157, slot=18, rnti=0x1234, data_scrambling_id=500,
                                 dmrs_scrambling_id=500, additional_position=2))
    add_pusch(out, "msg3_hopping", grant((block(16, 3), block(41, 3)), 2, 120, slot=9, rnti=0xFFF0,
                                         data_scrambling_id=1007, dmrs_scrambling_id=1007))
    add_pusch(out, "fallback_64qam", grant(block(4, 40), 6, 772, slot=19, additional_position=2))
    add_pusch(out, "two_symbols", grant(block(5, 12), 2, 449, mapping_type="B", start_symbol=12,
                                        symbols=2, cdm_groups_without_data=1))

    for port in range(4):
        add_pusch(out, f"port{port}", grant(block(7, 6), 4, 490, dmrs_port=port, n_scid=port % 2,
                                            dmrs_scrambling_id=65535 - port, slot=19))
    for port in range(2):
        add_pusch(out, f"one_cdm_group_port{port}",
                  grant(block(20, 9), 6, 567, dmrs_port=port, cdm_groups_without_data=1))
    for position in range(4):
        add_pusch(out, f"type_a_pos{position}", grant(block(30, 4), 4, 378, symbols=12,
                                                      additional_position=position))
        add_pusch(out, f"type_b_pos{position}", grant(block(30, 4), 4, 378, mapping_type="B",
                                                      start_symbol=2, symbols=11,
                                                      additional_position=position))
    add_pusch(out, "type_a_position3", grant(block(0, 5), 2, 449, type_a_position=3, symbols=10))
    add_pusch(out, "hopping_type_b", grant((block(3, 8), block(33, 8)), 4, 434, mapping_type="B",
                                           start_symbol=3, symbols=10))
    add_pusch(out, "scattered_blocks",
              grant(block(0, 4) + block(12, 4) + block(24, 8) + block(48, 3), 4, 616))
    add_pusch(out, "bwp_offset", grant(block(3, 10), 2, 602, carrier_start=17, bwp_start=29))
    limit = tbs.tbs_lbrm(51, 1, 8)
    for rv in range(1, 4):
        add_pusch(out, f"rv{rv}", grant(block(10, 24), 6, 719, rv=rv))
        add_pusch(out, f"rv{rv}_lbrm", grant(block(0, 51), 8, 885, rv=rv, tbs_lbrm=limit))
    return out


def build_pusch_uci():
    out = VectorFile(PUSCH_DESCRIPTION)
    usual = Offsets(9, 6, 6, 3)
    for qm, rate_x1024 in ((2, 449), (4, 490), (6, 567), (8, 754)):
        for bits in (1, 2):
            add_pusch(out, f"qm{qm}/ack{bits}", grant(block(6, 5), qm, rate_x1024, offsets=usual),
                      (bits, 0, 0))
        add_pusch(out, f"qm{qm}/ack1_csi1", grant(block(6, 5), qm, rate_x1024, offsets=usual),
                  (1, 1, 0))
        add_pusch(out, f"qm{qm}/ack2_csi2_csi4", grant(block(6, 8), qm, rate_x1024, offsets=usual),
                  (2, 2, 4))
    for name, sizes, blocks in (("ack3", (3, 0, 0), 4), ("ack11", (11, 0, 0), 4),
                                ("ack12", (12, 0, 0), 6), ("ack20", (20, 0, 0), 8),
                                ("csi4", (0, 4, 0), 4), ("csi7_csi11", (0, 7, 11), 8),
                                ("ack4_csi4", (4, 4, 0), 6), ("ack2_csi20_csi30", (2, 20, 30), 20),
                                ("ack22_csi12_csi19", (22, 12, 19), 24)):
        add_pusch(out, f"parts/{name}", grant(block(9, blocks), 4, 434, offsets=usual), sizes)
        first, second = block(1, blocks), block(50 - blocks, blocks)
        add_pusch(out, f"hopping/{name}", grant((first, second), 4, 434, offsets=usual), sizes)
    add_pusch(out, "full_band/ack4_csi4", grant(block(0, 51), 6, 666, offsets=usual), (4, 4, 0))
    add_pusch(out, "alpha/ack11", grant(block(0, 2), 2, 157, offsets=Offsets(15, 0, 0, 0)),
              (11, 0, 0))
    add_pusch(out, "alpha/ack2_csi11", grant(block(0, 2), 2, 157, offsets=Offsets(12, 18, 0, 1)),
              (2, 11, 0))
    add_pusch(out, "one_cdm_group/ack2_csi4", grant(block(2, 6), 4, 434, offsets=usual,
                                                    cdm_groups_without_data=1), (2, 4, 0))
    return out


def build_uci_mapping():
    """Placement alone, over many allocations."""
    out = VectorFile(
        "UCI on PUSCH with UL-SCH: coded symbols and placement, TS 38.212 V17.13.0 6.3.2.4 and "
        "6.2.7. owner[l][k] over the PUSCH symbols and subcarriers: 1 DM-RS symbol element without "
        "data, 2 UL-SCH, 3 HARQ-ACK, 4 CSI part 1, 5 CSI part 2. owner_rate_matched, only with 1 "
        "or 2 HARQ-ACK bits: before they overwrite reserved elements. dmrs_symbol_mask counts from "
        "the first PUSCH symbol. code_block_bits: sum of K_r, filler bits included. n_ul_sch: "
        "elements that enter the UL-SCH rate matching. Streams fill their elements in the order of "
        "l, then k; if the part of the first hop does not fit into that hop, step 2 or 3 continues "
        "in the second hop and order[l][k], -1 without a symbol, gives the position in the "
        "stream.")
    for name, g, sizes in mapping_grants():
        add_mapping(out, name, g, sizes)
    return out


def mapping_grants():
    """(name, grant, UCI sizes) of every case of uci_mapping.vec."""
    shapes = ((1, 14, 1, False, 2), (1, 14, 2, False, 2), (2, 12, 1, False, 1), (3, 14, 1, True, 2),
              (5, 14, 0, False, 2), (8, 10, 1, False, 2), (8, 14, 1, True, 1),
              (12, 14, 1, False, 2))
    parts = ((0, 0, 0), (1, 0, 0), (2, 0, 0), (3, 0, 0), (11, 0, 0), (19, 0, 0), (20, 0, 0),
             (0, 4, 0), (0, 11, 0), (0, 12, 0), (0, 5, 5), (1, 4, 0), (2, 4, 4), (2, 12, 40),
             (3, 4, 0), (5, 11, 11), (14, 14, 14))
    levels = ((2, 157, Offsets(9, 6, 6, 3)), (4, 434, Offsets(4, 13, 13, 0)),
              (6, 772, Offsets(12, 18, 10, 2)), (8, 754, Offsets(13, 17, 14, 1)))
    for blocks, symbols, position, hopping, groups in shapes:
        for qm, rate_x1024, offsets in levels:
            prb = (block(0, blocks),) * (2 if hopping else 1)
            g = grant(prb, qm, rate_x1024, symbols=symbols, additional_position=position,
                      cdm_groups_without_data=groups, offsets=offsets)
            for sizes in parts:
                counts = mapping_counts(g, sizes)[-1]
                # alpha may leave no element for one of the parts
                if all(count or not bits for bits, count in zip(sizes, (counts.ack, *counts[2:]))):
                    yield (f"rb{blocks}_l{symbols}_pos{position}_hop{int(hopping)}_cdm{groups}"
                           f"_qm{qm}/ack{sizes[0]}_csi{sizes[1]}_csi{sizes[2]}"), g, sizes


def mapping_counts(g, sizes):
    """(transport block size, code blocks, elements, coded symbols)."""
    size, where = transport_block_size(g), pusch.allocation(g)
    plan = segmentation.plan(size + crc.length(segmentation.transport_block_crc(size)),
                             segmentation.base_graph(size, g.rate))
    counts = uci_multiplexing.coded_symbols(sizes, g.offsets, [len(e) for e in where.uci],
                                            where.dmrs, plan.blocks * plan.k)
    return size, plan, where, counts


def add_mapping(out, name, g, sizes):
    size, plan, where, counts = mapping_counts(g, sizes)
    placement = uci_multiplexing.multiplex(where.ul_sch, where.uci, where.dmrs, where.hops,
                                           sizes[0], counts)

    def owners(values):
        full = np.full((g.symbols, 12 * len(g.prb[0])), uci_multiplexing.DMRS, dtype=np.uint8)
        full[:, :values.shape[1]][values > 0] = values[values > 0]
        return full

    out.add(name, n_rb=len(g.prb[0]), n_symbols=g.symbols, freq_hopping=int(g.hopping),
            dmrs_symbol_mask=sum(1 << l for l in where.dmrs),
            n_cdm_groups_no_data=g.cdm_groups_without_data, qam_order=g.qm, tb_bits=size,
            code_block_bits=plan.blocks * plan.k, harq_bits=sizes[0], csi1_bits=sizes[1],
            csi2_bits=sizes[2], beta_offset_harq=g.offsets.ack, beta_offset_csi1=g.offsets.csi1,
            beta_offset_csi2=g.offsets.csi2, alpha_scaling=g.offsets.alpha, q_harq=counts.ack,
            q_harq_reserved=counts.reserved, q_csi1=counts.csi1, q_csi2=counts.csi2,
            n_ul_sch=placement.ul_sch, owner=owners(placement.final),
            **({"owner_rate_matched": owners(placement.rate_matched)} if 0 < sizes[0] <= 2 else {}),
            **({} if raster_order(placement) else {"order": placement.order.astype(np.int16)}))


# --- PUCCH -----------------------------------------------------------------------------------


def add_format_0(out, name, slot, start, symbols, hopping, mode, n_id, m_0, harq, sr):
    m_cs = pucch.format_0_shift(harq, sr)
    hops = [l if hopping else 0 for l in range(symbols)]
    out.add(f"f0/{name}", slot=slot, start_symbol=start, n_symbols=symbols,
            freq_hopping=int(hopping), group_hopping=mode, hopping_id=n_id,
            initial_cyclic_shift=m_0, harq_bits=len(harq), positive_sr=int(sr), m_cs=m_cs,
            **({"harq": Bits(harq)} if harq else {}),
            group=np.array([pucch.base_sequence(mode, n_id, slot, hop)[0] for hop in hops],
                           dtype=np.uint8),
            shift=np.array([pucch.cyclic_shift(n_id, slot, start + l, m_0, m_cs)
                            for l in range(symbols)], dtype=np.uint8),
            re=cf32(pucch.format_0(slot, start, symbols, hopping, mode, n_id, m_0, m_cs)))


def add_format_1(out, name, slot, start, symbols, hopping, mode, n_id, m_0, occ, bits):
    out.add(f"f1/{name}", slot=slot, start_symbol=start, n_symbols=symbols,
            freq_hopping=int(hopping), group_hopping=mode, hopping_id=n_id,
            initial_cyclic_shift=m_0, occ_index=occ, bits=Bits(bits),
            re=cf32(pucch.format_1(slot, start, symbols, hopping, mode, n_id, m_0, occ, bits)))


def add_format_2(out, name, slot, start, crb, blocks, sizes, rnti, n_id, n_id_dmrs):
    uci = stimulus.bits(f"pucch/f2/{name}", sum(sizes))
    elements, coded = pucch.format_2(slot, start, crb, blocks, uci, rnti, n_id, n_id_dmrs)
    out.add(f"f2/{name}", slot=slot, start_symbol=start, n_symbols=len(crb), n_rb=blocks,
            crb=np.array(crb, dtype=np.uint16), rnti=rnti, data_scrambling_id=n_id,
            dmrs_scrambling_id=n_id_dmrs, harq_bits=sizes[0], sr_bits=sizes[1], csi1_bits=sizes[2],
            uci=Bits(uci), coded=Bits(coded), re=cf32(elements))


def occ_count(symbols, hopping):
    """Sequences that exist for every spreading factor of the transmission."""
    lengths = [dict(table)[symbols] for table in (pucch.PUCCH1_DATA_SYMBOLS,
                                                  pucch.PUCCH1_DMRS_SYMBOLS)]
    return min(len(PUCCH1_SEQUENCES[n])
               for row in lengths for n in (row[1:] if hopping else row[:1]))


def build_pucch():
    out = VectorFile(
        "PUCCH formats 0, 1 and 2, TS 38.211 V17.11.0 6.3.2, 6.4.1.3 and TS 38.213 V17.14.0 9.2. "
        "re[l][k]: symbols of the transmission and subcarriers of its resource blocks, unit "
        "amplitude. Formats 0 and 1 do not depend on the resource block. group_hopping: 0 neither, "
        "1 enable, 2 disable. f0: a positive SR alone has harq_bits = 0. f1: a positive SR alone "
        "is bits = 0. f2: crb[l] first common resource block of symbol l; uci = HARQ-ACK, SR, CSI.")
    # Every hypothesis of one resource, then the hopping modes and positions.
    for harq in ((), (0,), (1,), (0, 0), (0, 1), (1, 0), (1, 1)):
        for sr in (False, True):
            if harq or sr:
                label = "".join(map(str, harq)) or "none"
                add_format_0(out, f"harq_{label}_sr{int(sr)}", 8, 12, 2, True, pucch.NEITHER, 1, 4,
                             harq, sr)
    for mode in (pucch.NEITHER, pucch.ENABLE, pucch.DISABLE):
        for n_id in (0, 29, 500, 1023):
            for slot, start, symbols, hopping in ((0, 0, 1, False), (9, 13, 1, False),
                                                  (18, 2, 2, False), (19, 10, 2, True)):
                add_format_0(out, f"mode{mode}_id{n_id}_s{slot}_l{start}_n{symbols}", slot, start,
                             symbols, hopping, mode, n_id, (3 * n_id + slot) % 12, (1, 0), False)

    for symbols in range(4, 15):
        for hopping in (False, True):
            for occ in range(occ_count(symbols, hopping)):
                bits = [int(b) for b in stimulus.bits(f"f1/{symbols}/{hopping}/{occ}", 1 + occ % 2)]
                add_format_1(out, f"n{symbols}_hop{int(hopping)}_occ{occ}", 8, 14 - symbols,
                             symbols, hopping, pucch.NEITHER, 1, (5 * occ) % 12, occ, bits)
    for bits in ((0,), (1,), (0, 0), (0, 1), (1, 0), (1, 1)):
        add_format_1(out, "bits_" + "".join(map(str, bits)), 19, 0, 14, True, pucch.NEITHER, 1007,
                     0, 0, bits)
    for mode in (pucch.ENABLE, pucch.DISABLE):
        for n_id in (59, 1023):
            add_format_1(out, f"mode{mode}_id{n_id}", 17, 1, 12, True, mode, n_id, 7, 1, (1, 0))

    for sizes in ((3, 0, 0), (2, 1, 0), (0, 0, 4), (0, 1, 4), (4, 1, 4), (9, 1, 1), (12, 0, 0),
                  (14, 1, 4), (20, 0, 0), (18, 1, 4)):
        for symbols in (1, 2):
            blocks = 1 if sum(sizes) <= 4 else 2 if sum(sizes) <= 12 else 4
            crb = (2, 47)[:symbols] if blocks <= 2 else (2, 40)[:symbols]
            add_format_2(out, "harq{}_sr{}_csi{}".format(*sizes) + f"_n{symbols}", 8, 12, crb,
                         blocks, sizes, C_RNTI, 1, 1)
    add_format_2(out, "wide", 19, 0, (100, 100), 16, (100, 1, 40), 65535, 1023, 65535)
    add_format_2(out, "frc_22_bits", 8, 12, (0, 97), 9, (22, 0, 0), 0x1234, 500, 501)
    add_format_2(out, "frc_4_bits", 8, 13, (0,), 4, (4, 0, 0), 0x1234, 500, 501)
    return out


# --- PRACH -----------------------------------------------------------------------------------


def add_preamble(out, name, index, rate_hz, carrier_prb, root, zone, preamble, frequency_start,
                 fd_occasion=0, carrier_start=0, bwp_start=0):
    occasion = prach.occasions(index, rate_hz)[-1]
    u, shift = zadoff_chu.preambles(root, zone)[preamble]
    subcarrier = prach.first_subcarrier(carrier_prb, carrier_start, bwp_start, frequency_start,
                                        fd_occasion)
    slot_start = (occasion.slot % 2) * rate_hz // 2000
    out.add(name, config_index=index, root_sequence_index=root, zcz_config=zone,
            preamble_index=preamble, u=u, c_v=shift, carrier_n_rb=carrier_prb,
            offset_to_carrier=carrier_start, bwp_start=bwp_start, freq_start_rb=frequency_start,
            fd_occasion=fd_occasion, sample_rate_hz=rate_hz, slot=occasion.slot,
            start_symbol=occasion.symbol, start_sample=occasion.start - slot_start,
            cp=occasion.prefix, useful=occasion.useful, first_subcarrier=subcarrier,
            samples=cf32(prach.signal(u, shift, occasion, subcarrier, rate_hz)))


def build_prach():
    out = VectorFile(
        "PRACH samples with L_RA = 139 and 30 kHz, TS 38.211 V17.11.0 5.3.2, 6.3.3: cp + useful "
        "samples from start_sample of the slot on, elements with unit amplitude, frequency 0 = "
        "carrier centre, first_subcarrier = K*k_1 + k-bar. No phase compensation (5.4). "
        "occasions/*: slot, start symbol, first sample in the subframe and cyclic prefix at "
        "23.04 MS/s of every occasion of a frame with n_f mod x = y, Table 6.3.3.2-3.")
    for preamble in (0, 1, 31, 63):
        add_preamble(out, f"a2_20mhz/p{preamble}", 100, 23040000, 51, 0, 14, preamble, 4)
    add_preamble(out, "a2_20mhz/root100", 100, 23040000, 51, 100, 14, 17, 39)
    add_preamble(out, "a2_40mhz/p5", 100, 46080000, 106, 1, 14, 5, 4)
    add_preamble(out, "a2_40mhz/fd1", 100, 46080000, 106, 1, 14, 62, 0, fd_occasion=1,
                 carrier_start=10, bwp_start=30)
    for preamble in (0, 44):
        add_preamble(out, f"b4_20mhz/p{preamble}", 159, 23040000, 51, 7, 14, preamble, 4)
    add_preamble(out, "b4_40mhz/p2", 159, 46080000, 106, 7, 14, 2, 90)
    add_preamble(out, "b4_20mhz/symbol2", 160, 23040000, 51, 7, 0, 3, 0)
    for index, (name, *_) in PRACH_CONFIGURATIONS_TDD:
        if name in ("A2", "B4"):
            x, y = prach.frames(index)
            rows = prach.occasions(index, 23040000)
            out.add(f"occasions/{index}", x=x, y=y, format=ord(name[0]) << 8 | int(name[1]),
                    slot=np.array([row.slot for row in rows], dtype=np.uint8),
                    symbol=np.array([row.symbol for row in rows], dtype=np.uint8),
                    start_sample=np.array([row.start for row in rows], dtype=np.uint16),
                    cp=np.array([row.prefix for row in rows], dtype=np.uint16))
    return out


if __name__ == "__main__":
    driver.run("uplink", {
        "pusch.vec": build_pusch,
        "pusch_uci.vec": build_pusch_uci,
        "uci_mapping.vec": build_uci_mapping,
        "pucch.vec": build_pucch,
        "prach.vec": build_prach,
    })
