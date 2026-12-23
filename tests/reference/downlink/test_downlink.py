#!/usr/bin/env python3
"""Checks of the downlink model: a receiver written from the resource maps, hand-worked mappings and
the balance conditions of the test models."""

import pathlib
import sys
import unittest

import numpy as np

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1]))

from coding import crc, polar
from common import driver, vecfile
from downlink import csi_rs, nr_tm, pdcch, pdsch
from downlink.tables_38212 import PBCH_PAYLOAD_INTERLEAVER
from ofdm import modulation
from sequences import gold, reference_signals


def stored(name):
    return vecfile.read(driver.VECTORS / "downlink" / name)


def hard_bits(symbols, qm):
    """Nearest constellation point after removing a common amplitude."""
    points = modulation.constellation(qm)
    labels = np.abs(np.asarray(symbols)[:, None] - points[None, :]).argmin(axis=1)
    return (labels[:, None] >> np.arange(qm - 1, -1, -1) & 1).reshape(-1).astype(np.uint8)


def full_slot(case):
    """14 x 12*N_RB from the stored rows."""
    slot = np.zeros((14, 12 * case["n_rb"]), dtype=complex)
    first = case["first_symbol"]
    slot[first:first + len(case["grid"])] = case["grid"]
    return slot


def undo_polar(f, k):
    """Information bits of a downlink polar codeword of which every bit is known."""
    n = polar.code_exponent(k, len(f), 9)
    length = 2**n
    y = np.zeros(length, dtype=np.uint8)  # shortened bits are zero
    y[:min(length, len(f))] = f[:length]
    x = np.zeros(length, dtype=np.uint8)
    x[polar.sub_block_index(length)] = y
    step = 1
    while step < length:  # G_N is its own inverse
        x = x.reshape(-1, 2, step)
        x[:, 0] ^= x[:, 1]
        x = x.reshape(-1)
        step *= 2
    chosen, _ = polar.bit_sets(length, k, len(f), 0, 0)
    c = np.zeros(k, dtype=np.uint8)
    c[polar.interleave_input(np.arange(k), 1)] = x[sorted(chosen)]
    return c


def read_pbch_word(c, n_id):
    """(MIB with SFN field, SFN, half frame, k_SSB MSB) from the 56 bits."""
    g, bits = PBCH_PAYLOAD_INTERLEAVER, c[:32].copy()
    v = 2 * int(bits[g[7]]) + int(bits[g[8]])
    positions = [i for i in range(32) if i not in (g[7], g[8], g[10])]
    bits[positions] ^= gold.sequence(n_id, 29, 29 * v)
    sfn = int("".join(str(bits[g[j]]) for j in range(10)), 2)
    others = [int(bits[g[j]]) for j in range(14, 32)]
    mib = others[:1] + [int(bits[g[j]]) for j in range(6)] + others[1:]
    return mib, sfn, int(bits[g[10]]), int(bits[g[11]])


class SsPbchBlock(unittest.TestCase):
    def test_every_system_frame(self):
        for name, case in stored("ssb.vec").items():
            if not name.startswith("all_sfn/"):
                continue
            self.assertEqual(case["c"].shape, (1024, 2, 56))
            for sfn in range(1024):
                for half in range(2):
                    c = case["c"][sfn][half]
                    self.assertEqual(crc.remainder(c, "24C"), 0)
                    mib, read_sfn, read_half, msb = read_pbch_word(c, case["n_id"])
                    self.assertEqual((read_sfn, read_half, msb), (sfn, half, case["k_ssb"] >> 4))
                    self.assertEqual(mib[:1] + mib[7:], case["mib"][[0, *range(7, 24)]].tolist())
                    self.assertEqual(int("".join(map(str, mib[1:7])), 2), sfn >> 4)

    def test_blocks_decode(self):
        for name, case in stored("ssb.vec").items():
            if not name.startswith("block/"):
                continue
            block, v, n_id = case["block"], case["n_id"] % 4, case["n_id"]
            data = [block[l][k] for l in (1, 2, 3) for k in range(240)
                    if k % 4 != v and (l != 2 or k < 48 or k > 191)]
            self.assertEqual(len(data), 432)
            bits = hard_bits(data, 2)
            self.assertTrue(np.array_equal(bits, case["coded"]), name)
            bits ^= gold.sequence(n_id, 864 * 8)[864 * case["block_index"]:][:864]
            self.assertTrue(np.array_equal(bits[512:], bits[:352]), "repetition of 512 coded bits")
            self.assertTrue(np.array_equal(undo_polar(bits, 56), case["c"]), name)

            pilots = np.array([block[l][k] for l in (1, 2, 3) for k in range(v, 240, 4)
                               if l != 2 or k < 48 or k > 191])
            i = case["block_index"] + 1
            c_init = 2048 * i * (n_id // 4 + 1) + 64 * i + n_id % 4
            np.testing.assert_allclose(pilots, reference_signals.sequence(c_init, 144), atol=1e-6)
            self.assertFalse(block[0][:56].any() or block[0][183:].any())
            self.assertFalse(block[2][48:56].any() or block[2][183:192].any())
            np.testing.assert_allclose(np.abs(block[0][56:183]), 10 ** (case["pss_offset_db"] / 20),
                                       rtol=1e-6)
            np.testing.assert_allclose(np.abs(block[2][56:183]), 1, rtol=1e-6)

    def test_position_on_the_raster(self):
        """Subcarrier 120 of the block sits on SS_REF = 3000 MHz + 1.44 MHz * (GSCN - 7499)
        (TS 38.104 V17.23.0 Table 5.4.3.1-1) for the carriers of docs/phy.md 1.3."""
        cases = stored("ssb.vec")
        for name, centre_arfcn, gscn in (("20mhz_gscn7839", 632628, 7839),
                                         ("20mhz_gscn7915", 640000, 7915),
                                         ("40mhz_gscn7839", 632628, 7839),
                                         ("40mhz_gscn7923", 640000, 7923)):
            case = cases[f"carrier/{name}"]
            used = np.flatnonzero(np.abs(case["grid"][1]) > 0)
            self.assertEqual((used[-1] - used[0] + 1, len(used)), (240, 240))
            centre_hz = 3000000000 + 15000 * (centre_arfcn - 600000)
            block_hz = centre_hz + 30000 * (int(used[0]) + 120 - 6 * case["n_rb"])
            self.assertEqual(block_hz, 3000000000 + 1440000 * (gscn - 7499), name)
            self.assertEqual(case["first_symbol"], (2, 8)[case["block_index"]])


def coreset_regs(case):
    """cce_regs from the configuration fields alone: TS 38.213 clause 10.1, TS 38.211 clause 7.3.2.2."""
    start = case["bwp_start"]
    crbs = range(start, start + case["bwp_size"])
    if case["coreset_type"] == 1:
        while start % 6:
            start += 1
        string = f"{case['freq_domain_bitmap']:045b}"  # first bit: lowest group
        crbs = [start + rb for rb in range(6 * 45) if string[rb // 6] == "1"]
    regs = np.array([(crb, case["start_symbol"] + l) for crb in crbs for l in range(case["n_symbols"])])
    if not case["cce_reg_mapping"]:
        return regs.reshape(-1, 6, 2)
    bundles = regs.reshape(-1, case["reg_bundle_size"], 2)
    # Bundle numbers fill a matrix of R rows by rows and leave it by columns.
    order = np.arange(len(bundles)).reshape(case["interleaver_size"], -1).T.reshape(-1)
    return bundles[(order + case["shift_index"]) % len(bundles)].reshape(-1, 6, 2)


class Pdcch(unittest.TestCase):
    # TS 38.211 clause 7.4.1.3.2: first resource block of CORESET 0, otherwise CRB 0.
    REFERENCE_CRB = {"coreset0_al4_si": 2, "coreset0_al8_ra": 2, "coreset0_two_symbols": 31,
                     "uss_levels": 0, "uss_al16": 0, "uss_gaps_three_symbols": 0,
                     "uss_bundle_of_two": 0, "uss_late_symbols": 0, "all_contiguous_rbs": 0}

    # frequencyDomainResources of TS 38.331 up to the last one; CORESET 0 has none.
    GROUPS = {"coreset0_al4_si": "", "coreset0_al8_ra": "", "coreset0_two_symbols": "",
              "uss_levels": "11111111", "uss_al16": "1111111111111111",
              "uss_gaps_three_symbols": "1011011", "uss_bundle_of_two": "11111111",
              "uss_late_symbols": "01111", "all_contiguous_rbs": "11111111"}

    def test_frequency_domain_bitmap(self):
        """docs/phy.md 6.3: the integer value of the 45-bit string, first bit most significant."""
        self.assertEqual({name: case["freq_domain_bitmap"]
                          for name, case in stored("pdcch.vec").items()},
                         {name: int(groups.ljust(45, "0"), 2) for name, groups in self.GROUPS.items()})

    def test_configuration_gives_the_regs(self):
        cases = stored("pdcch.vec")
        self.assertEqual({name: case["reference_crb"] for name, case in cases.items()},
                         self.REFERENCE_CRB)
        for name, case in cases.items():
            self.assertEqual(case["coreset_type"], 0 if name.startswith("coreset0") else 1, name)
            regs = coreset_regs(case)
            self.assertTrue(np.array_equal(regs, case["cce_regs"]), name)
            self.assertEqual(sorted(set(regs[..., 0].reshape(-1).tolist())),
                             case["coreset_crbs"].tolist(), name)
            for crb in case["coreset_crbs"].tolist():
                self.assertIn(crb, range(case["bwp_start"], case["bwp_start"] + case["bwp_size"]))

    def test_candidates_start_at_multiples_of_their_level(self):
        """TS 38.213 clause 10.1: the first CCE is L times an integer, inside the CORESET."""
        for name, case in stored("pdcch.vec").items():
            for cce, level in zip(case["cce_index"].tolist(), case["aggregation_level"].tolist()):
                self.assertEqual(cce % level, 0, name)
                self.assertLessEqual(cce + level, len(case["cce_regs"]), name)
        coreset = pdcch.Coreset(range(48), 0, 1, 0)
        self.assertRaises(ValueError, pdcch.write, None, coreset, 2, 4, None, 0, 0)
        self.assertRaises(ValueError, pdcch.write, None, coreset, 8, 1, None, 0, 0)

    def test_coreset_inside_the_bandwidth_part(self):
        """51 blocks from CRB 7: seven groups of six fit after CRB 12, an eighth does not."""
        pdcch.configured_coreset(False, 7, 51, [0] * 6 + [1], 0, 1, None)
        self.assertRaises(ValueError, pdcch.configured_coreset, False, 7, 51, [0] * 7 + [1], 0, 1, None)

    def test_interleaver_by_hand(self):
        """48 RB, one symbol, L = 6, R = 2, shift 41: eight bundles, C = 4 and f(x) = 1 5 2 6 3 7 4 0
        since 41 mod 8 = 1. The CORESET starts at CRB 2."""
        regs = stored("pdcch.vec")["coreset0_al8_ra"]["cce_regs"]
        self.assertEqual([int(regs[cce][0][0]) for cce in range(8)],
                         [2 + 6 * f for f in (1, 5, 2, 6, 3, 7, 4, 0)])
        self.assertEqual(regs[0].tolist(), [[8 + i, 0] for i in range(6)])

    def test_time_first_numbering(self):
        regs = stored("pdcch.vec")["uss_levels"]["cce_regs"]
        self.assertEqual(regs[1].tolist(), [[3, 0], [3, 1], [4, 0], [4, 1], [5, 0], [5, 1]])

    def test_every_reg_belongs_to_one_cce(self):
        for name, case in stored("pdcch.vec").items():
            regs = [tuple(reg) for cce in case["cce_regs"].tolist() for reg in cce]
            self.assertEqual(len(regs), len(set(regs)), name)
            self.assertEqual(len(regs), len(case["coreset_crbs"]) * case["n_symbols"], name)

    def test_coreset_bitmap(self):
        """Bandwidth part from CRB 7: the first group of six starts at CRB 12."""
        self.assertEqual(pdcch.coreset_crbs(7, [1, 0, 1]), [*range(12, 18), *range(24, 30)])
        self.assertEqual(pdcch.coreset_crbs(6, [1])[0], 6)

    def test_candidates_decode(self):
        decoded = 0
        for name, case in stored("pdcch.vec").items():
            slot, start = full_slot(case), case["offset_to_carrier"]
            touched = np.zeros(slot.shape, dtype=bool)
            for i, level in enumerate(case["aggregation_level"].tolist()):
                first = int(case["cce_index"][i])
                regs = sorted((int(l), int(crb)) for cce in case["cce_regs"][first:first + level]
                              for crb, l in cce)
                amplitude = 10 ** (case["power_offset_db"][i] / 20)
                data, pilots = [], []
                for l, crb in regs:
                    row = slot[l, 12 * (crb - start):12 * (crb - start) + 12] / amplitude
                    touched[l, 12 * (crb - start):12 * (crb - start) + 12] = True
                    data += [row[k] for k in range(12) if k % 4 != 1]
                    pilots.append(row[1::4])
                    # DM-RS: r(3n + k') with n counted from the reference point
                    n = crb - self.REFERENCE_CRB[name]
                    c_init = (2**17 * (14 * case["slot"] + l + 1) * (2 * case["dmrs_id"] + 1)
                              + 2 * case["dmrs_id"]) % 2**31
                    np.testing.assert_allclose(pilots[-1], reference_signals.sequence(c_init, 3, 3 * n),
                                               atol=1e-6, err_msg=name)
                bits = hard_bits(data, 2)
                self.assertEqual(len(bits), 108 * level)
                c_init = (int(case["scrambling_rnti"][i]) * 65536 + int(case["scrambling_id"][i])) % 2**31
                bits ^= gold.sequence(c_init, len(bits))
                self.assertTrue(np.array_equal(bits, case[f"coded_{i}"]), name)

                payload, rnti = case[f"payload_{i}"], int(case["rnti"][i])
                masked = crc.remainder(np.concatenate([np.ones(24, dtype=np.uint8), payload]), "24C")
                masked ^= rnti
                expected = np.concatenate([payload, [masked >> b & 1 for b in range(23, -1, -1)]])
                recoded = polar.encode(expected.astype(np.uint8), len(bits), polar.DOWNLINK).f
                self.assertTrue(np.array_equal(recoded, bits), name)

                k = len(payload) + 24
                length = 2 ** polar.code_exponent(k, len(bits), 9)
                if len(bits) < length and 16 * k <= 7 * len(bits):
                    continue  # punctured: the inverse below needs every coded bit
                self.assertTrue(np.array_equal(undo_polar(bits, k), expected), name)
                decoded += 1
            if case["wideband_dmrs"]:
                for crb in case["coreset_crbs"].tolist():
                    column = 12 * (crb - start)
                    symbols = slice(case["start_symbol"], case["start_symbol"] + case["n_symbols"])
                    self.assertTrue(slot[symbols, column + 1:column + 12:4].all())
                    touched[symbols, column + 1:column + 12:4] = True
            self.assertFalse(slot[~touched].any(), name)
        self.assertGreater(decoded, 0)


class VrbToPrb(unittest.TestCase):
    def test_by_hand(self):
        # 12 VRBs, L = 2: bundles 0..5, C = 3, f = 0 3 1 4 2 and the last one stays
        self.assertEqual(pdsch.vrb_to_prb("dedicated", True, 0, 12),
                         [0, 1, 6, 7, 2, 3, 8, 9, 4, 5, 10, 11])
        # Start 3, L = 4: bundles of 1, 4, 4, 2 blocks, C = 2, f = 0 2 1
        self.assertEqual(pdsch.vrb_to_prb("dedicated", True, 3, 11, 4),
                         [0, 5, 6, 7, 8, 1, 2, 3, 4, 9, 10])
        # Common search space, (1 + 2) mod 2 = 1: bundles of 1, 2, 2, 2, 2 from PRB 2, f = 0 2 1 3
        self.assertEqual(pdsch.vrb_to_prb("css", True, 1, 51, 2, 2, 9), [2, 5, 6, 3, 4, 7, 8, 9, 10])
        # CORESET 0: bundles count from its first block whatever its position
        self.assertEqual(pdsch.vrb_to_prb("type0_css", True, 1, 51, 2, 2, 8),
                         [2, 3, 6, 7, 4, 5, 8, 9])
        self.assertEqual(pdsch.vrb_to_prb("css", False, 0, 51, 2, 7, 4), [7, 8, 9, 10])

    def test_stored_maps_are_one_to_one(self):
        for name, case in stored("vrb_to_prb.vec").items():
            common = case["vrb_context"] != 0
            first = case["coreset_start"] if common else 0
            size = case["n_init"] if common else case["bwp_size"]
            prb = case["prb"].tolist()
            self.assertEqual(sorted(prb), list(range(first, first + size)), name)
            if case["vrb_interleaved"] and case["vrb_context"] != 2:
                # Bundles are aligned to multiples of L in the common resource block grid.
                length = 2 if common else case["vrb_bundle_size"]
                for a, b in zip(prb, prb[1:]):
                    if (case["bwp_start"] + b) % length:
                        self.assertEqual(b, a + 1, name)


class Pdsch(unittest.TestCase):
    # data elements worked out by hand: blocks * symbols * 12 minus what is taken
    ELEMENTS = {
        "sib1": 48 * 12 * 12 - 3 * 48 * 12,
        "around_ssb": 51 * 12 * 12 - 51 * 12 - 21 * 4 * 12,  # k_SSB > 0: 21 blocks
        "around_csi_rs": 51 * 13 * 12 - 2 * 51 * 12 - 2 * 3 * 51 - 51,
        "around_coreset": 51 * 14 * 12 - 2 * 51 * 12 - 24 * 2 * 12,
        "full_20mhz_256qam": 6732,       # docs/phy.md 5.2
        "full_40mhz_256qam_rv0": 13992,  # docs/phy.md 5.2
        "one_cdm_group": 20 * 12 * 12 - 2 * 20 * 6,
        "special_slot": 20 * 5 * 12 - 20 * 12,
        "type0_groups": (7 + 8 + 8 + 2) * (12 - 3) * 12,
        "single_prb_four_dmrs": (12 - 4) * 12,
    }
    MASKS = {"sib1": (2, 7, 11), "around_ssb": (2,), "around_csi_rs": (2, 11), "special_slot": (2,),
             "type_a_pos3": (3, 11), "single_prb_four_dmrs": (2, 5, 8, 11)}
    # TS 38.211 clause 7.4.1.1.2: CORESET 0 for SIB1; CRB 0 for the RAR, Msg4 and dedicated PDSCH.
    REFERENCE_CRB = {"sib1": 2, "rar": 0, "msg4_odd_start": 0}

    def test_dmrs_reference_point(self):
        for name, case in stored("pdsch.vec").items():
            self.assertEqual(case["reference_crb"], self.REFERENCE_CRB.get(name, 0), name)

    def test_element_counts(self):
        cases = stored("pdsch.vec")
        for name, count in self.ELEMENTS.items():
            self.assertEqual(cases[name]["g_bits"], count * cases[name]["qm"], name)
        for name, symbols in self.MASKS.items():
            self.assertEqual(cases[name]["dmrs_symbol_mask"], sum(1 << l for l in symbols), name)
        self.assertEqual(cases["full_20mhz_256qam"]["tb_bits"], 50184)
        self.assertEqual(cases["full_40mhz_256qam_rv0"]["tb_bits"], 104496)
        self.assertEqual(cases["full_40mhz_256qam_rv0"]["n_cb"], 14189)
        # 6 DM-RS elements per symbol leave 132 per block: N_info = 2640*6*567/1024 = 8770.8, rounded
        # to 34*256 = 8704; two code blocks: 16*ceil(8728/16) - 24. With 12 per symbol: 7936.
        self.assertEqual(cases["one_cdm_group"]["tb_bits"], 8712)

    def test_grids_demodulate(self):
        for name, case in stored("pdsch.vec").items():
            slot = full_slot(case)
            start = 12 * (case["bwp_start"] - case["offset_to_carrier"])
            context = ("dedicated", "css", "type0_css")[case["vrb_context"]]
            prb = pdsch.vrb_to_prb(context, bool(case["vrb_interleaved"]), case["bwp_start"],
                                   case["bwp_size"], case["vrb_bundle_size"], case["coreset_start"],
                                   case["n_init"])
            free = np.ones(slot.shape, dtype=bool)
            for first, count, symbols, elements in case["reserved"].tolist():
                for crb in range(first, first + count):
                    for l in range(14):
                        for k in range(12):
                            if symbols >> l & elements >> k & 1:
                                free[l, 12 * (crb - case["offset_to_carrier"]) + k] = False
            if case["rate_match_ssb"]:
                low = (12 * case["offset_to_point_a"] + case["k_ssb"]) // 2
                low -= 12 * case["offset_to_carrier"]
                l = (2, 8)[case["block_index"]]
                free[l:l + 4, low // 12 * 12:-(-(low + 240) // 12) * 12] = False

            amplitude = 10 ** (case["power_offset_db"] / 20)
            boost = np.sqrt(2) if case["n_cdm_groups_no_data"] == 2 else 1  # -3 dB, checked to 1 %
            data, expected = [], np.zeros(slot.shape, dtype=bool)
            for l in range(case["start_symbol"], case["start_symbol"] + case["n_symbols"]):
                pilot = case["dmrs_symbol_mask"] >> l & 1
                c_init = (2**17 * (14 * case["slot"] + l + 1) * (2 * case["dmrs_scrambling_id"] + 1)
                          + 2 * case["dmrs_scrambling_id"] + case["n_scid"]) % 2**31
                for vrb in case["vrbs"].tolist():
                    column = start + 12 * prb[vrb]
                    if pilot:
                        n = case["bwp_start"] + prb[vrb] - self.REFERENCE_CRB.get(name, 0)
                        expected[l, column:column + 12:2] = True
                        np.testing.assert_allclose(
                            slot[l, column:column + 12:2],
                            reference_signals.sequence(c_init, 6, 6 * n) * amplitude * boost, rtol=0.01)
                    for k in range(12):
                        if pilot and (k % 2 == 0 or case["n_cdm_groups_no_data"] == 2):
                            continue
                        if free[l, column + k]:
                            data.append(slot[l, column + k] / amplitude)
                            expected[l, column + k] = True
            bits = hard_bits(data, case["qm"])
            bits ^= gold.sequence(case["rnti"] * 32768 + case["data_scrambling_id"], len(bits))
            self.assertTrue(np.array_equal(bits, case["g"]), name)
            self.assertFalse(slot[~expected].any(), name)
            self.assertTrue(slot[expected].all(), name)

    def test_dmrs_power(self):
        """beta_DMRS = 10^(3/20) for two CDM groups without data (TS 38.214 Table 4.1-1)."""
        case = stored("pdsch.vec")["full_20mhz_256qam"]
        np.testing.assert_allclose(np.abs(full_slot(case)[2][::2]), 10 ** (3 / 20), rtol=1e-6)
        self.assertFalse(full_slot(case)[2][1::2].any())

    # Table 7.4.1.1.2-3, mapping type A, additional positions for pos0 .. pos3 as printed in TS 38.211
    # V15.8.0 (l_1 = 11); up to l_d = 7 there are none.
    ADDITIONAL = {8: ("", "7", "7", "7"), 9: ("", "7", "7", "7"),
                  10: ("", "9", "6 9", "6 9"), 11: ("", "9", "6 9", "6 9"),
                  12: ("", "9", "6 9", "5 8 11"),
                  13: ("", "11", "7 11", "5 8 11"), 14: ("", "11", "7 11", "5 8 11")}

    def test_position_table(self):
        """Every entry; l_d < 3 does not exist, l_0 = 3 excludes l_d = 3 and pos3."""
        table = stored("pdsch_dmrs_positions.vec")["type_a"]["symbol_mask"]
        self.assertEqual(table.shape, (2, 4, 15))
        for l0 in (2, 3):
            for position in range(4):
                for duration in range(15):
                    expected = 0
                    if duration >= 3 and (l0 == 2 or (duration > 3 and position < 3)):
                        more = self.ADDITIONAL.get(duration, ("",) * 4)[position].split()
                        expected = sum(1 << int(l) for l in (l0, *more))
                    self.assertEqual(int(table[l0 - 2][position][duration]), expected,
                                     (l0, position, duration))

    def test_overlap_with_dmrs_is_refused(self):
        self.assertRaises(ValueError, pdsch.Allocation, [0, 1], 0, range(14), [2, 11], 2,
                          pdsch.ssb_elements([1], 2))

    def test_resource_block_groups(self):
        """Bandwidth part of 105 blocks from CRB 1: P = 8, groups of 7, 8, .., 8 and 2."""
        groups = pdsch.resource_block_groups(1, 105)
        self.assertEqual([len(g) for g in groups], [7] + [8] * 12 + [2])
        self.assertEqual(groups[1], list(range(7, 15)))


class CsiRs(unittest.TestCase):
    def test_positions_by_hand(self):
        self.assertEqual(csi_rs.elements(1, 0b0010, 3, 8, 1), [(8, 1, 24), (8, 5, 25), (8, 9, 26)])
        self.assertEqual(csi_rs.elements(2, 1 << 11, 1, 5, 2), [(5, 11, 5), (6, 11, 6)])
        self.assertEqual(csi_rs.elements(2, 1, 0.5, 8, 4), [(8, 0, 4), (10, 0, 5)])
        self.assertEqual(csi_rs.elements(2, 1, 0.5, 8, 4, True), [(9, 0, 4), (11, 0, 5)])

    def test_stored_grids(self):
        for name, case in stored("csi_rs.vec").items():
            c_init = (1024 * (14 * case["slot"] + case["l0"] + 1) * (2 * case["scrambling_id"] + 1)
                      + case["scrambling_id"]) % 2**31
            r = reference_signals.sequence(c_init, int(case["m"].max()) + 1)
            columns = 12 * (case["crb"].astype(int) - case["offset_to_carrier"]) + case["subcarrier"]
            slot = full_slot(case)
            np.testing.assert_allclose(slot[case["l0"], columns],
                                       r[case["m"]] * 10 ** (case["power_offset_db"] / 20), rtol=1e-6)
            slot[case["l0"], columns] = 0
            self.assertFalse(slot.any(), name)


class TestModels(unittest.TestCase):
    def test_pn23(self):
        """O.150 5.6 inverted: 23 zeros first, then the complement of x(n) = x(n-18) + x(n-23)."""
        x = 1 - nr_tm.pn23(5000).astype(int)
        self.assertEqual(x[:23].tolist(), [1] * 23)
        self.assertTrue(np.array_equal(x[23:], (x[5:-18] + x[:-23]) % 2))

    def test_measured_groups_by_hand(self):
        """TM3.2: 51 PRB: P = 4, min(floor(28.8/4), (11 - 1)/2 + 1) = 6 groups, the last one 11;
        106 PRB: P = 8, min(floor(61.8/8), 12/2 + 1) = 7 groups, the last one 12."""
        for model, n_rb, chosen, p in (("3.2", 51, [1, 3, 5, 7, 9, 11], 4),
                                       ("3.2", 106, [1, 3, 5, 7, 9, 11, 12], 8),
                                       ("3.3", 106, [1, 3, 5, 7, 9, 12], 8),
                                       ("1.2", 51, [1, 3, 5, 11], 4)):
            groups, size, blocks = nr_tm.balanced_groups(model, n_rb)
            self.assertEqual((groups, size), (chosen, p))
            self.assertTrue(all(len(blocks[g]) == p for g in chosen))

    def test_users_by_hand(self):
        """TS 38.141-1 Table 4.9.2.3.2-1 with the tables of clauses 4.9.2.2.1 to 4.9.2.2.8.

        model/N_RB: {n_RNTI: (number of PRBs, Q_m, level in dB)}. The blocks that only balance the
        power are QPSK in TM3.2 and TM3.3 and belong to user 0, the measured ones to user 1.
        """
        def rest(n_rb, count, level):  # level of the other blocks: total power as at 0 dB
            blocks = n_rb - 3
            return 10 * np.log10((blocks - 10 ** (level / 10) * count) / (blocks - count))

        expected = {
            "tm1.1/n51": {0: (48, 2, 0), 2: (3, 2, 0)}, "tm1.1/n106": {0: (103, 2, 0), 2: (3, 2, 0)},
            "tm3.1/n51": {0: (48, 6, 0), 2: (3, 6, 0)},
            "tm3.1a/n51": {0: (48, 8, 0), 2: (3, 8, 0)}, "tm3.1a/n106": {0: (103, 8, 0), 2: (3, 8, 0)},
            "tm2/n51": {2: (1, 6, 0)}, "tm2a/n51": {2: (1, 8, 0)}, "tm2a/n106": {2: (1, 8, 0)},
            "tm1.2/n51": {0: (16, 2, 3), 1: (32, 2, rest(51, 16, 3)), 2: (3, 2, 0)},
            "tm3.2/n51": {0: (24, 2, rest(51, 24, -3)), 1: (24, 4, -3), 2: (3, 2, 0)},
            "tm3.2/n106": {0: (47, 2, rest(106, 56, -3)), 1: (56, 4, -3), 2: (3, 2, 0)},
            "tm3.3/n51": {0: (24, 2, rest(51, 24, -6)), 1: (24, 2, -6), 2: (3, 2, 0)},
            "tm3.3/n106": {0: (55, 2, rest(106, 48, -6)), 1: (48, 2, -6), 2: (3, 2, 0)},
        }
        cases = stored("nr_fr1_tm.vec")
        self.assertEqual({name.split("_")[0] for name in cases}, set(expected))
        for name, case in cases.items():
            users = expected[name.split("_")[0]]
            self.assertEqual(case["user_rnti"].tolist(), sorted(users), name)
            for i, (count, qm, level) in enumerate(users[rnti] for rnti in sorted(users)):
                self.assertEqual((len(case[f"prbs_{i}"]), int(case["user_qm"][i])), (count, qm), name)
                self.assertAlmostEqual(case["user_power_db"][i], level, places=9, msg=name)
            if "tm2" not in name:
                self.assertEqual(case[f"prbs_{len(users) - 1}"].tolist(), [0, 1, 2], name)

    def test_stored_grids(self):
        for name, case in stored("nr_fr1_tm.vec").items():
            slot, symbols, n_rb = full_slot(case), case["n_symbols"], case["n_rb"]
            single = name.startswith(("tm2/", "tm2a/"))
            power, blocks = 0.0, []
            for i, rnti in enumerate(case["user_rnti"].tolist()):
                prbs, ratio = case[f"prbs_{i}"], 10 ** (case["user_power_db"][i] / 10)
                blocks += prbs.tolist()
                power += len(prbs) * ratio
                columns = [12 * prb + k for prb in prbs.tolist() for k in range(12)]
                data = []
                for l in range(case["user_start_symbol"][i], symbols):
                    row = slot[l, columns] / np.sqrt(ratio)
                    data.append(row[1::2] if case["dmrs_symbol_mask"] >> l & 1 else row)
                    if case["dmrs_symbol_mask"] >> l & 1:
                        np.testing.assert_allclose(np.abs(row[::2]), 1, rtol=1e-5)
                qm = int(case["user_qm"][i])
                bits = hard_bits(np.concatenate(data), qm)
                bits ^= gold.sequence(rnti * 32768 + 1, len(bits))
                self.assertTrue(np.array_equal(bits, case[f"bits_{i}"]), name)
            if single:
                self.assertEqual(blocks, [(0, n_rb // 2, n_rb - 1)[case["slot"] % 3]])
            else:
                # every PRB once, and the boosted and deboosted levels keep the total power
                self.assertEqual(sorted(blocks), list(range(n_rb)))
                self.assertAlmostEqual(power, n_rb, places=9)
                self.assertTrue(slot[:symbols].all())
            self.assertFalse(slot[symbols:].any())

    def test_sequence_continues_over_slots(self):
        cases = stored("nr_fr1_tm.vec")
        for model in ("1.1", "3.2"):
            for i in range(len(cases[f"tm{model}/n51_slot0"]["user_rnti"])):
                first = cases[f"tm{model}/n51_slot0"][f"bits_{i}"]
                second = cases[f"tm{model}/n51_slot1"][f"bits_{i}"]
                joined = np.concatenate([first, second])
                self.assertTrue(np.array_equal(joined, nr_tm.pn23(len(joined))))


if __name__ == "__main__":
    unittest.main()
