#!/usr/bin/env python3
"""Downlink vectors on the resource grid: SSB, PDCCH, PDSCH, CSI-RS and NR-FR1-TM."""

import pathlib
import sys

import numpy as np

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1]))

from coding import segmentation, tbs
from common import decibel, driver, stimulus
from common.vecfile import Bits, VectorFile
from downlink import csi_rs, nr_tm, pdcch, pdsch, ssb
from downlink.grid import SYMBOLS, SlotGrid

GRID_TEXT = ("grid[i][k]: symbol first_symbol + i, subcarrier k of the carrier (12*n_rb); every other "
             "element of the slot is zero. CRB = common resource block; the carrier starts at CRB "
             "offset_to_carrier.")


def grid_fields(grid):
    """The symbols from the first to the last used one."""
    symbols = np.flatnonzero(grid.used.any(axis=1))
    first, last = int(symbols[0]), int(symbols[-1])
    return {"n_rb": grid.n_rb, "offset_to_carrier": grid.offset_to_carrier, "first_symbol": first,
            "grid": grid.values[first:last + 1].astype(np.complex64)}


def mask(positions):
    return sum(1 << p for p in positions)


# --- SS/PBCH block ---------------------------------------------------------------------------


def mib_bits(label):
    """24 message bits; the SFN field is left at zero as L2 delivers it."""
    bits = stimulus.bits(f"mib/{label}", 24)
    bits[0:7] = 0
    return bits


def build_ssb():
    out = VectorFile("SS/PBCH block, L_max = 8, Case C, TS 38.212 V17.13.0 7.1 and TS 38.211 "
                     "V17.11.0 7.4.3. mib: 24-bit BCCH-BCH message with systemFrameNumber = 0; the "
                     "transmitted SFN is in sfn. c: 56 bits before the channel coder; coded: 864 "
                     "scrambled bits; block[l][k]: 4 x 240 elements relative to the SSS amplitude. "
                     f"carrier/*: {GRID_TEXT} offset_to_point_a and k_ssb count 15 kHz units.")
    for n_id, k_ssb in ((0, 0), (1007, 20)):
        mib = mib_bits(f"all_sfn/{n_id}")
        words = [[ssb.information_bits(mib, sfn, half, k_ssb, n_id) for half in range(2)]
                 for sfn in range(1024)]
        out.add(f"all_sfn/id{n_id}", n_id=n_id, k_ssb=k_ssb, mib=Bits(mib), c=Bits(np.array(words)))

    for n_id, sfn, half, k_ssb, index, offset in (
            (0, 0, 0, 0, 0, 0.0), (1, 1, 0, 12, 0, 0.0), (2, 2, 1, 16, 0, 3.0),
            (500, 517, 0, 20, 0, 0.0), (1007, 1023, 1, 22, 0, 3.0), (335, 646, 0, 6, 1, 0.0),
            (770, 100, 0, 2, 7, 0.0)):
        mib = mib_bits(f"block/{n_id}")
        c = ssb.information_bits(mib, sfn, half, k_ssb, n_id)
        out.add(f"block/id{n_id}_sfn{sfn}_hf{half}_ssb{index}", n_id=n_id, sfn=sfn, half_frame=half,
                k_ssb=k_ssb, block_index=index, pss_offset_db=offset, mib=Bits(mib), c=Bits(c),
                coded=Bits(ssb.coded_bits(c, n_id, index)),
                block=ssb.block(c, n_id, index, offset).astype(np.complex64))

    for name, n_rb, start, point_a, k_ssb, index in (
            ("20mhz_gscn7839", 51, 0, 32, 0, 0), ("20mhz_gscn7915", 51, 0, 24, 20, 0),
            ("40mhz_gscn7839", 106, 0, 86, 12, 0), ("40mhz_gscn7923", 106, 0, 144, 8, 1),
            ("20mhz_carrier_at_crb7", 51, 7, 40, 10, 0)):
        n_id, sfn = 41, 300
        mib = mib_bits(f"carrier/{name}")
        c = ssb.information_bits(mib, sfn, 0, k_ssb, n_id)
        grid = SlotGrid(n_rb, start)
        ssb.place(grid, ssb.block(c, n_id, index), index, point_a, k_ssb)
        out.add(f"carrier/{name}", n_id=n_id, sfn=sfn, half_frame=0, k_ssb=k_ssb,
                offset_to_point_a=point_a, block_index=index, pss_offset_db=0.0, mib=Bits(mib),
                **grid_fields(grid))
    return out


# --- PDCCH -----------------------------------------------------------------------------------


def add_pdcch(out, name, carrier, bwp, symbols, candidates, slot, dmrs_id, groups=(), mapping=None,
              coreset0=False, wideband=False):
    """bwp: (first CRB, size); groups: bit per six resource blocks, none for CORESET 0, which fills the
    bandwidth part; symbols: (first, number);
    mapping: (L, R, n_shift) if interleaved; candidates: (payload size, RNTI, n_RNTI and n_ID of the
    scrambling, first CCE, level, dB)."""
    coreset = pdcch.configured_coreset(coreset0, *bwp, groups, *symbols, mapping)
    grid = SlotGrid(*carrier)
    fields = {}
    for i, (size, rnti, n_rnti, n_id, cce, level, power_db) in enumerate(candidates):
        payload = stimulus.bits(f"pdcch/{name}/{i}", size)
        coded = pdcch.encode(payload, rnti, level)
        pdcch.write(grid, coreset, cce, level, pdcch.scrambled_bits(coded, n_rnti, n_id), slot,
                    dmrs_id, decibel.amplitude(power_db), wideband)
        fields.update({f"payload_{i}": Bits(payload), f"coded_{i}": Bits(coded)})
    columns = list(zip(*candidates))
    bundle, rows, shift = mapping or (6, 0, 0)
    out.add(name, slot=slot, dmrs_id=dmrs_id, bwp_start=bwp[0], bwp_size=bwp[1],
            start_symbol=coreset.start_symbol, n_symbols=coreset.n_symbols,
            freq_domain_bitmap=mask(44 - g for g, bit in enumerate(groups) if bit),
            cce_reg_mapping=int(mapping is not None), reg_bundle_size=bundle, interleaver_size=rows,
            shift_index=shift, coreset_type=0 if coreset0 else 1, reference_crb=coreset.reference_crb,
            wideband_dmrs=int(wideband), coreset_crbs=np.array(coreset.crbs, dtype=np.uint16),
            cce_regs=np.array([[(crb, l) for crb, l in coreset.regs(cce)]
                               for cce in range(coreset.n_cce)], dtype=np.uint16),
            rnti=np.array(columns[1], dtype=np.uint16),
            scrambling_rnti=np.array(columns[2], dtype=np.uint16),
            scrambling_id=np.array(columns[3], dtype=np.uint16),
            cce_index=np.array(columns[4], dtype=np.uint8),
            aggregation_level=np.array(columns[5], dtype=np.uint8),
            power_offset_db=np.array(columns[6], dtype=np.float64), **fields, **grid_fields(grid))


def build_pdcch():
    out = VectorFile("PDCCH, TS 38.212 V17.13.0 7.3.2-7.3.4 and TS 38.211 V17.11.0 7.3.2, 7.4.1.3. "
                     "Configuration as in PdcchPdu, docs/phy.md 6.3: bwp_start in CRB; coreset_type 0: "
                     "CORESET 0, the bwp_size resource blocks from bwp_start, freq_domain_bitmap is "
                     "unused and 0; coreset_type 1: freq_domain_bitmap is the value of the 45-bit "
                     "string frequencyDomainResources, the bit of weight 2^(44 - g) selects resource "
                     "blocks 6g .. 6g + 5 from CRB 6*ceil(bwp_start/6). cce_reg_mapping: 1 interleaved; "
                     "reg_bundle_size L, interleaver_size R, shift_index n_shift; wideband_dmrs: 1 for "
                     "precoderGranularity = allContiguousRBs. payload_i: DCI bits; coded_i: rate "
                     "matched bits before scrambling; coreset_crbs, cce_regs[j][r] = (CRB, symbol) of "
                     "REG r of CCE j and reference_crb, the CRB of the DM-RS reference point, follow "
                     f"from the configuration. {GRID_TEXT}")
    n_id, small, large = 41, (51, 0), (106, 0)
    # CORESET 0 of index 11: 48 RB, one symbol, L = 6, R = 2, shift N_ID (TS 38.213 Table 13-4)
    zero = {"bwp": (2, 48), "symbols": (0, 1), "mapping": (6, 2, n_id), "coreset0": True}
    add_pdcch(out, "coreset0_al4_si", small, **zero, slot=10, dmrs_id=n_id,
              candidates=[(39, 0xFFFF, 0, n_id, 0, 4, 0.0)])
    add_pdcch(out, "coreset0_al8_ra", small, **zero, slot=0, dmrs_id=n_id,
              candidates=[(39, 0x000B, 0, n_id, 0, 8, 0.0)])
    add_pdcch(out, "coreset0_two_symbols", large, bwp=(31, 48), symbols=(0, 2),
              mapping=(6, 2, 1007), coreset0=True, slot=11, dmrs_id=1007,
              candidates=[(41, 0xFFFF, 0, 1007, 0, 8, 0.0), (41, 0x4601, 0, 1007, 8, 4, 0.0)])

    # UE-specific CORESETs: DM-RS counted from CRB 0
    own = {"bwp": (0, 51), "groups": [1] * 8, "symbols": (0, 2)}
    add_pdcch(out, "uss_levels", small, **own, slot=3, dmrs_id=500,
              candidates=[(44, 0x4601, 0x4601, 500, 0, 1, 0.0), (44, 0x4602, 0x4602, 500, 2, 2, 3.0),
                          (50, 0x4603, 0x4603, 500, 4, 4, -3.0), (62, 0x4604, 0x4604, 500, 8, 8, 0.0)])
    add_pdcch(out, "uss_al16", large, bwp=(0, 106), groups=[1] * 16, symbols=(0, 1), slot=19,
              dmrs_id=65535, candidates=[(140, 0xFFEF, 0xFFEF, 65535, 0, 16, 0.0)])
    add_pdcch(out, "uss_gaps_three_symbols", (51, 7), bwp=(7, 51), groups=[1, 0, 1, 1, 0, 1, 1],
              symbols=(0, 3), mapping=(3, 3, 274), slot=7, dmrs_id=78,
              candidates=[(70, 0x1234, 0, 77, 4, 4, 0.0), (12, 0x0001, 0x0001, 78, 0, 1, 0.0)])
    add_pdcch(out, "uss_bundle_of_two", small, bwp=(0, 51), groups=[1] * 8, symbols=(1, 1),
              mapping=(2, 6, 5), slot=4, dmrs_id=9, candidates=[(45, 0x7FFF, 0x7FFF, 9, 4, 4, 0.0)])
    add_pdcch(out, "uss_late_symbols", small, bwp=(0, 51), groups=[0, 1, 1, 1, 1], symbols=(12, 2),
              mapping=(2, 2, 0), slot=5, dmrs_id=41, candidates=[(40, 0x4601, 0, 41, 0, 8, 0.0)])
    add_pdcch(out, "all_contiguous_rbs", small, **own, slot=2, dmrs_id=500, wideband=True,
              candidates=[(44, 0x4601, 0x4601, 500, 4, 4, 0.0)])
    return out


# --- PDSCH -----------------------------------------------------------------------------------


def build_vrb_to_prb():
    out = VectorFile("VRB-to-PRB mapping, TS 38.211 V17.11.0 7.3.1.6. prb[n]: PRB of the bandwidth "
                     "part for VRB n. context: 0 dedicated, 1 css, 2 type0_css; bwp_start in CRB, "
                     "coreset_start in PRB of the bandwidth part.")
    contexts = ("dedicated", "css", "type0_css")

    def add(context, interleaved, bwp_start, bwp_size, bundle=2, coreset_start=0, n_init=0):
        prb = pdsch.vrb_to_prb(contexts[context], interleaved, bwp_start, bwp_size, bundle,
                               coreset_start, n_init)
        out.add(f"{contexts[context]}/i{int(interleaved)}_b{bwp_start}_{bwp_size}_l{bundle}"
                f"_c{coreset_start}_{n_init}", vrb_context=context, vrb_interleaved=int(interleaved),
                bwp_start=bwp_start, bwp_size=bwp_size, vrb_bundle_size=bundle,
                coreset_start=coreset_start, n_init=n_init, prb=np.array(prb, dtype=np.uint16))

    for size in (51, 106, 48, 24, 7, 4, 2, 1):
        for start in range(4):
            for bundle in (2, 4):
                add(0, True, start, size, bundle)
    add(0, False, 0, 51)
    add(0, False, 3, 106)
    for bwp_start, bwp_size, coreset_start in ((0, 51, 2), (0, 106, 31), (3, 51, 2), (5, 106, 58),
                                               (0, 51, 0), (1, 51, 3)):
        for n_init in (48, 24):
            for context in (1, 2):
                for interleaved in (False, True):
                    add(context, interleaved, bwp_start, bwp_size, 2, coreset_start, n_init)
    # Without CORESET 0 the initial bandwidth part, which can be odd, sets the size.
    for bwp_start in (0, 1):
        add(1, True, bwp_start, 51, 2, 0, 51)
    return out


def build_dmrs_positions():
    out = VectorFile("PDSCH DM-RS symbols, mapping type A, single symbol, TS 38.211 V17.11.0 Table "
                     "7.4.1.1.2-3. symbol_mask[l0-2][pos][l_d]: bit l = symbol l of the slot; 0 where "
                     "the table has no entry. l0 = 3 excludes l_d = 3 and pos3 (7.4.1.1.2).")
    table = np.zeros((2, 4, 15), dtype=np.uint16)
    for l0 in (2, 3):
        for position in range(4):
            for duration in range(3, 15):
                if l0 == 2 or (duration > 3 and position < 3):
                    table[l0 - 2, position, duration] = mask(
                        pdsch.dmrs_symbols(l0, position, duration - 1))
    out.add("type_a", symbol_mask=table)
    return out


CONTEXT = {"dedicated": 0, "css": 1, "type0_css": 2}


def add_pdsch(out, name, *, carrier=(51, 0), bwp=(0, 51), slot, rnti, vrbs, symbols, l0=2, position=1,
              cdm=2, mcs, rv=0, layers_lbrm=1, qm_lbrm=8, context="dedicated", interleaved=False,
              bundle=2, coreset_start=0, n_init=0, data_id, dmrs_id, n_scid=0, block=None, reserved=(),
              power_db=0.0):
    """mcs: (R*1024, Q_m). block: (offset_to_point_a, k_ssb, block index) to rate match around."""
    rate_x1024, qm = mcs
    prb = pdsch.vrb_to_prb(context, interleaved, *bwp, bundle, coreset_start, n_init)
    first, count = symbols
    dmrs = pdsch.dmrs_symbols(l0, position, first + count - 1)
    blocked = pdsch.reserved_elements(reserved)
    if block:
        blocked |= pdsch.ssb_elements(ssb.overlapping_crbs(*block[:2]),
                                      ssb.FIRST_SYMBOLS[block[2]] % SYMBOLS)
    allocation = pdsch.Allocation([prb[v] for v in vrbs], bwp[0], range(first, first + count), dmrs,
                                  cdm, blocked)
    g_bits = allocation.coded_bits(qm)
    rate = tbs.code_rate(rate_x1024)
    dmrs_re = len(dmrs) * (12 if cdm == 2 else 6)
    size = tbs.transport_block_size(tbs.resource_elements(count, dmrs_re, 0, len(vrbs)), rate, qm, 1)
    lbrm = tbs.tbs_lbrm(bwp[1], layers_lbrm, qm_lbrm)
    tb = stimulus.bits(f"pdsch/{name}", size)
    plan, n_cb, lengths, g = pdsch.encode(tb, rate, qm, g_bits, rv, lbrm)

    grid = SlotGrid(*carrier)
    reference = bwp[0] + coreset_start if context == "type0_css" else 0
    pdsch.write(grid, allocation, pdsch.scrambled_bits(g, rnti, data_id), qm, slot, reference, dmrs_id,
                n_scid, power_db)
    ssb_fields = dict(zip(("offset_to_point_a", "k_ssb", "block_index"), block)) if block else {}
    out.add(name, slot=slot, rnti=rnti, bwp_start=bwp[0], bwp_size=bwp[1], qm=qm,
            rate_x1024=float(rate_x1024), rv=rv, tb_bits=size, tbs_lbrm=lbrm,
            base_graph=segmentation.base_graph(size, rate), code_blocks=plan.blocks, n_cb=n_cb,
            data_scrambling_id=data_id, reference_crb=reference, dmrs_symbol_mask=mask(dmrs),
            dmrs_scrambling_id=dmrs_id, n_scid=n_scid, n_cdm_groups_no_data=cdm,
            vrbs=np.array(vrbs, dtype=np.uint16), vrb_context=CONTEXT[context],
            vrb_interleaved=int(interleaved), vrb_bundle_size=bundle, coreset_start=coreset_start,
            n_init=n_init, start_symbol=first, n_symbols=count, rate_match_ssb=int(block is not None),
            **ssb_fields,
            reserved=np.array(reserved or [(0, 0, 0, 0)], dtype=np.uint16), power_offset_db=power_db,
            g_bits=g_bits, e=np.array(lengths, dtype=np.uint32), tb=Bits(tb), g=Bits(g),
            **grid_fields(grid))


def build_pdsch():
    out = VectorFile("PDSCH, one layer, DM-RS type 1 port 1000: TS 38.212 V17.13.0 7.2, TS 38.211 "
                     "V17.11.0 7.3.1 and 7.4.1.1, TS 38.214 V17.16.0 4.1 and 5.1.4. tb -> g (before "
                     "scrambling) -> grid. vrbs: assigned VRBs; vrb_context: 0 dedicated, 1 css, 2 "
                     "type0_css; reserved[i] = (first CRB, RBs, symbol mask, subcarrier mask), all "
                     "zero if unused; tbs_lbrm in bits. "
                     f"{GRID_TEXT}")
    si_rnti, c_rnti = 0xFFFF, 0x4601
    # DCI format 1_0: additional position pos2, two CDM groups without data
    add_pdsch(out, "sib1", slot=10, rnti=si_rnti, vrbs=range(48), symbols=(2, 12), position=2,
              mcs=(193, 2), qm_lbrm=6, context="type0_css", interleaved=True, coreset_start=2,
              n_init=48, data_id=41, dmrs_id=41)
    add_pdsch(out, "rar", slot=1, rnti=0x000B, vrbs=range(4, 12), symbols=(1, 13), position=2,
              mcs=(120, 2), qm_lbrm=6, context="css", coreset_start=2, n_init=48, data_id=41,
              dmrs_id=41)
    add_pdsch(out, "msg4_odd_start", carrier=(106, 3), bwp=(3, 106), slot=12, rnti=c_rnti,
              vrbs=range(5, 26), symbols=(2, 12), position=2, mcs=(379, 2), qm_lbrm=6, context="css",
              interleaved=True, coreset_start=58, n_init=48, data_id=1007, dmrs_id=1007)

    # Rate matching around the block with index 1 (symbols 8 to 11); pos0 keeps the DM-RS clear of it
    add_pdsch(out, "around_ssb", slot=0, rnti=c_rnti, vrbs=range(51), symbols=(2, 12), position=0,
              mcs=(490, 4), data_id=300, dmrs_id=300, block=(24, 20, 1))
    add_pdsch(out, "around_ssb_partly", slot=0, rnti=0x4602, vrbs=range(28, 45), symbols=(0, 14),
              position=0, mcs=(616, 6), interleaved=True, bundle=4, data_id=300, dmrs_id=7,
              n_scid=1, block=(32, 0, 1))

    # TRS in symbols 5 and 9, one CSI-RS element per RB in symbol 13, a two-symbol CORESET
    trs = [(0, 51, 1 << 5 | 1 << 9, 0b000100010001), (0, 51, 1 << 13, 1 << 3)]
    add_pdsch(out, "around_csi_rs", slot=6, rnti=c_rnti, vrbs=range(51), symbols=(1, 13),
              mcs=(948, 8), data_id=1023, dmrs_id=65535, n_scid=1, reserved=trs)
    add_pdsch(out, "around_coreset", slot=2, rnti=c_rnti, vrbs=range(51), symbols=(0, 14),
              mcs=(822, 6), data_id=1, dmrs_id=500, interleaved=True, bundle=2,
              reserved=[(6, 24, 0b11, 0xFFF)])

    add_pdsch(out, "full_20mhz_256qam", slot=5, rnti=0xFFEF, vrbs=range(51), symbols=(1, 13),
              mcs=(948, 8), data_id=0, dmrs_id=0)
    for rv in (0, 2):
        add_pdsch(out, f"full_40mhz_256qam_rv{rv}", carrier=(106, 0), bwp=(0, 106), slot=19,
                  rnti=c_rnti, vrbs=range(106), symbols=(1, 13), mcs=(948, 8), rv=rv, data_id=512,
                  dmrs_id=512)
    groups = pdsch.resource_block_groups(1, 105)
    add_pdsch(out, "type0_groups", carrier=(106, 0), bwp=(1, 105), slot=8, rnti=c_rnti,
              vrbs=[v for i in (0, 2, 3, 13) for v in groups[i]], symbols=(2, 12), position=2,
              mcs=(658, 4), data_id=9, dmrs_id=10)
    add_pdsch(out, "one_cdm_group", slot=4, rnti=c_rnti, vrbs=range(10, 30), symbols=(2, 12), cdm=1,
              mcs=(567, 6), data_id=2, dmrs_id=3, power_db=-3.0)
    add_pdsch(out, "special_slot", slot=7, rnti=c_rnti, vrbs=range(20), symbols=(1, 5),
              mcs=(308, 2), data_id=41, dmrs_id=41, power_db=3.0)
    add_pdsch(out, "type_a_pos3", slot=14, rnti=c_rnti, vrbs=range(40, 51), symbols=(3, 11), l0=3,
              position=1, mcs=(434, 4), rv=3, data_id=41, dmrs_id=41)
    add_pdsch(out, "single_prb_four_dmrs", slot=15, rnti=c_rnti, vrbs=[50], symbols=(2, 12),
              position=3, mcs=(120, 2), rv=1, data_id=41, dmrs_id=41)
    return out


# --- CSI-RS ----------------------------------------------------------------------------------


def build_csi_rs():
    out = VectorFile("One-port CSI-RS, TS 38.211 V17.11.0 7.4.1.5: row 1 (tracking, density 3) and row "
                     "2 (density 1 or 0.5). crb, subcarrier, m: element i carries r(m[i]). start_rb "
                     f"counts CRBs. {GRID_TEXT}")
    for name, carrier, row, bitmap, density, start, n_rb, odd, slot, symbol, n_id, power_db in (
            ("trs_20mhz_first", (51, 0), 1, 0b0001, 3, 0, 51, 0, 6, 4, 41, 0.0),
            ("trs_20mhz_second", (51, 0), 1, 0b0001, 3, 0, 51, 0, 6, 8, 41, 0.0),
            ("trs_40mhz", (106, 0), 1, 0b1000, 3, 0, 52, 0, 17, 10, 1023, 3.0),
            ("trs_carrier_at_crb7", (51, 7), 1, 0b0010, 3, 8, 48, 0, 1, 5, 0, 0.0),
            ("cqi", (51, 0), 2, 1 << 3, 1, 0, 51, 0, 3, 13, 500, 0.0),
            ("cqi_40mhz", (106, 0), 2, 1 << 11, 1, 0, 106, 0, 19, 13, 1, -3.0),
            ("half_density_even", (106, 5), 2, 1 << 0, 0.5, 8, 100, 0, 0, 12, 7, 0.0),
            ("half_density_odd", (106, 5), 2, 1 << 6, 0.5, 8, 100, 1, 0, 12, 7, 0.0)):
        places = csi_rs.elements(row, bitmap, density, start, n_rb, bool(odd))
        grid = SlotGrid(*carrier)
        csi_rs.write(grid, places, slot, symbol, n_id, power_db)
        out.add(name, row=row, freq_bitmap=bitmap, density=float(density), odd_prbs=odd,
                start_rb=start, n_rb_csi=n_rb, slot=slot, l0=symbol, scrambling_id=n_id,
                power_offset_db=power_db, crb=np.array([p[0] for p in places], dtype=np.uint16),
                subcarrier=np.array([p[1] for p in places], dtype=np.uint8),
                m=np.array([p[2] for p in places], dtype=np.uint16), **grid_fields(grid))
    return out


# --- NR-FR1-TM -------------------------------------------------------------------------------


def build_test_models():
    out = VectorFile("NR-FR1-TM, TS 38.141-1 V17.20.0 4.9.2, 30 kHz TDD, N_ID_cell = 1. user_*: one "
                     "entry per PDSCH; prbs_i, bits_i (before scrambling) belong to entry i; "
                     "user_power_db: PDSCH EPRE relative to the PDCCH EPRE; one CDM group without "
                     "data; DM-RS symbols in dmrs_symbol_mask; pdcch_bits: one CCE in PRB 0-2, "
                     f"symbols 0-1. {GRID_TEXT}")
    selection = [(model, 51, slot) for model in nr_tm.MODELS for slot in (0, 1)]
    selection += [("1.1", 51, 7), ("3.2", 51, 17), ("2", 51, 2)]
    selection += [(model, 106, 1) for model in ("1.1", "3.1a", "3.2", "3.3", "2a")]
    for model, n_rb in sorted({(m, n) for m, n, _ in selection}):
        slots = {slot for m, n, slot in selection if (m, n) == (model, n_rb)}
        for slot, grid, control, content in nr_tm.frame(model, n_rb, slots):
            symbols = nr_tm.DL_SYMBOLS[slot % len(nr_tm.DL_SYMBOLS)]
            fields = {}
            for i, ((_, prbs, _, _, _), bits) in enumerate(content):
                fields.update({f"prbs_{i}": np.array(prbs, dtype=np.uint16), f"bits_{i}": Bits(bits)})
            listed = [user for user, _ in content]
            out.add(f"tm{model}/n{n_rb}_slot{slot}", slot=slot, n_symbols=symbols, n_id=1,
                    dmrs_symbol_mask=mask(pdsch.dmrs_symbols(2, 1, symbols - 1)),
                    pdcch_bits=Bits(control),
                    user_rnti=np.array([u[0] for u in listed], dtype=np.uint16),
                    user_qm=np.array([u[2] for u in listed], dtype=np.uint8),
                    user_power_db=np.array([decibel.from_power_ratio(u[3]) for u in listed]),
                    user_start_symbol=np.array([u[4] for u in listed], dtype=np.uint8), **fields,
                    **grid_fields(grid))
    return out


if __name__ == "__main__":
    driver.run("downlink", {
        "ssb.vec": build_ssb,
        "pdcch.vec": build_pdcch,
        "vrb_to_prb.vec": build_vrb_to_prb,
        "pdsch_dmrs_positions.vec": build_dmrs_positions,
        "pdsch.vec": build_pdsch,
        "csi_rs.vec": build_csi_rs,
        "nr_fr1_tm.vec": build_test_models,
    })
