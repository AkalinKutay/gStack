#!/usr/bin/env python3
"""Checks of the uplink model: examples worked by hand from the clauses, and a second way back from
the stored signals to the payload that shares no code with the transmitter."""

import pathlib
import sys
import unittest
from fractions import Fraction

import numpy as np

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1]))

from coding import crc, ldpc, polar, segmentation
from coding.tables_38212 import SMALL_BLOCK_BASIS
from common import driver, vecfile
from decoders import channel, ldpc_bp, polar_sc
from sequences.tables_38211 import LOW_PAPR_PHI
from uplink import dmrs, prach, pucch, pusch, uci_multiplexing
from uplink.tables_38211 import PRACH_CONFIGURATIONS_TDD, PUCCH1_SEQUENCES
from uplink.tables_38213 import BETA_OFFSET_CSI, BETA_OFFSET_HARQ_ACK

CACHE = {}


def stored(name):
    if name not in CACHE:
        CACHE[name] = vecfile.read(driver.VECTORS / "uplink" / name)
    return CACHE[name]


def gold(c_init, length):
    """Clause 5.2.1 of TS 38.211 with both generators as 31-bit registers; bit i is x(n + i)."""
    x1, x2, output = 1, c_init, np.empty(length, dtype=np.uint8)
    for n in range(-1600, length):
        if n >= 0:
            output[n] = (x1 ^ x2) & 1
        x1 = x1 >> 1 | ((x1 >> 3 ^ x1) & 1) << 30
        x2 = x2 >> 1 | ((x2 >> 3 ^ x2 >> 2 ^ x2 >> 1 ^ x2) & 1) << 30
    return output


def qpsk_reference(c_init, length):
    c = gold(c_init, 2 * length).astype(float)
    return ((1 - 2 * c[0::2]) + 1j * (1 - 2 * c[1::2])) / np.sqrt(2)


def hard_bits(symbols, qm):
    """Bits from comparisons with the decision thresholds of clause 5.1, axis by axis."""
    scale = np.sqrt({2: 2, 4: 10, 6: 42, 8: 170}[qm])
    bits = np.empty((len(symbols), qm), dtype=np.uint8)
    for axis, values in enumerate((symbols.real * scale, symbols.imag * scale)):
        for level in range(qm // 2):
            bits[:, axis + 2 * level] = values < 0
            values = 2 ** (qm // 2 - 1 - level) - np.abs(values)
    return bits.reshape(-1)


class Dmrs(unittest.TestCase):
    def test_positions(self):
        """docs/phy.md 3.3 and clause 6.4.1.1.3."""
        self.assertEqual(dmrs.positions("A", 0, 14, 1), [[2, 11]])
        self.assertEqual(dmrs.positions("A", 0, 14, 2), [[2, 7, 11]])
        self.assertEqual(dmrs.positions("A", 0, 14, 1, hopping=True), [[2, 6], [7, 11]])
        self.assertEqual(dmrs.positions("A", 0, 13, 1, type_a_position=3, hopping=True),
                         [[3], [6, 10]])
        self.assertEqual(dmrs.positions("B", 4, 10, 2), [[4, 8, 12]])
        self.assertEqual(dmrs.positions("B", 12, 2, 0), [[12]])
        self.assertRaises(ValueError, dmrs.positions, "A", 0, 3, 0)
        self.assertRaises(ValueError, dmrs.positions, "A", 1, 10, 0)
        self.assertRaises(ValueError, dmrs.positions, "A", 0, 14, 3, 3)

    def test_amplitude(self):
        self.assertEqual(dmrs.amplitude(1), 1)
        self.assertAlmostEqual(20 * np.log10(dmrs.amplitude(2)), 3, places=12)


class UciMultiplexing(unittest.TestCase):
    """One resource block, 14 symbols, sum of K_r = 100, worked by hand."""

    @staticmethod
    def elements(dmrs_symbols):
        row = [[] if l in dmrs_symbols else list(range(12)) for l in range(14)]
        return row, row

    def test_offsets(self):
        self.assertEqual((BETA_OFFSET_HARQ_ACK[2], BETA_OFFSET_CSI[5], BETA_OFFSET_CSI[0]),
                         ("2.500", "2.000", "1.125"))

    def test_without_hopping(self):
        # 12 symbols carry data: M = 144. ACK 1 bit: ceil(2.5*1.44) = 4, reserved for 2 bits
        # ceil(7.2) = 8, CSI part 1: ceil(4*2*1.44) = 12, part 2: ceil(3*1.125*1.44) = 5.
        data, uci = self.elements((2, 11))
        counts = uci_multiplexing.coded_symbols((1, 4, 3), uci_multiplexing.Offsets(2, 5, 0, 3),
                                                [len(e) for e in uci], (2, 11), 100)
        self.assertEqual(counts, (4, 8, 12, 5))
        m = uci_multiplexing.multiplex(data, uci, (2, 11), [14], 1, counts)
        expected = np.full((14, 12), uci_multiplexing.UL_SCH)
        expected[[2, 11]] = uci_multiplexing.NONE
        expected[0] = uci_multiplexing.CSI_PART1
        expected[1, [0, 2, 4, 6, 8]] = uci_multiplexing.CSI_PART2  # d = floor(12/5) = 2
        self.assertTrue(np.array_equal(m.rate_matched, expected))
        self.assertEqual(m.ul_sch, 144 - 12 - 5)
        self.assertEqual(m.reserved[3], list(range(8)))
        expected[3, [0, 2, 4, 6]] = uci_multiplexing.HARQ_ACK  # d = floor(8/4) = 2
        self.assertTrue(np.array_equal(m.final, expected))

    def test_csi_around_the_reserved_elements(self):
        # No HARQ-ACK: k = 0 .. 7 of symbol 3 are reserved all the same. CSI part 1 needs
        # ceil(11*2*1.44) = 32: symbols 0 and 1, 4 elements beside the reserved ones, then 4 of 12
        # with d = 3. Part 2 needs ceil(11*1.125*1.44) = 18 and uses the reserved elements.
        data, uci = self.elements((2, 11))
        counts = uci_multiplexing.coded_symbols((0, 11, 11), uci_multiplexing.Offsets(2, 5, 0, 3),
                                                [len(e) for e in uci], (2, 11), 100)
        self.assertEqual(counts, (0, 8, 32, 18))
        m = uci_multiplexing.multiplex(data, uci, (2, 11), [14], 0, counts)
        expected = np.full((14, 12), uci_multiplexing.UL_SCH)
        expected[[2, 11]] = uci_multiplexing.NONE
        expected[[0, 1]] = uci_multiplexing.CSI_PART1
        expected[3] = [uci_multiplexing.CSI_PART2] * 8 + [uci_multiplexing.CSI_PART1] * 4
        expected[4] = uci_multiplexing.CSI_PART2
        expected[4, [0, 3, 6, 9]] = uci_multiplexing.CSI_PART1
        expected[5, [0, 6]] = uci_multiplexing.CSI_PART2
        self.assertTrue(np.array_equal(m.final, expected))
        self.assertTrue(np.array_equal(m.rate_matched, expected))

    def test_with_hopping(self):
        # DM-RS in symbols 2 and 7. ACK 5 bits: ceil(5*2.5*1.44) = 18 = 9 + 9; CSI part 1: 6 + 6.
        data, uci = self.elements((2, 7))
        counts = uci_multiplexing.coded_symbols((5, 4, 0), uci_multiplexing.Offsets(2, 5, 0, 3),
                                                [len(e) for e in uci], (2, 7), 100)
        self.assertEqual(counts, (18, 0, 12, 0))
        m = uci_multiplexing.multiplex(data, uci, (2, 7), [7, 7], 5, counts)
        ack = {(l, k) for l in (3, 8) for k in range(9)}
        # Second hop: the 3 elements left in symbol 8, then 3 of 12 with d = 4 in symbol 9.
        csi = {(0, k) for k in range(0, 12, 2)} | {(8, k) for k in (9, 10, 11)} \
            | {(9, k) for k in (0, 4, 8)}
        for owner, where in ((uci_multiplexing.HARQ_ACK, ack), (uci_multiplexing.CSI_PART1, csi)):
            self.assertEqual(set(zip(*map(np.ndarray.tolist, np.nonzero(m.final == owner)))), where)

    def test_odd_count_with_hopping(self):
        # Clause 6.2.7: floor(7/2) = 3 symbols in the first hop (d = 4), 4 in the second (d = 3).
        data, uci = self.elements((2, 7))
        m = uci_multiplexing.multiplex(data, uci, (2, 7), [7, 7], 5,
                                       uci_multiplexing.Counts(7, 0, 0, 0))
        where = np.nonzero(m.final == uci_multiplexing.HARQ_ACK)
        self.assertEqual(where[0].tolist(), [3] * 3 + [8] * 4)
        self.assertEqual(where[1].tolist(), [0, 4, 8, 0, 3, 6, 9])

    def test_first_hop_continues_in_the_second(self):
        # 50 + 50 of 100 elements, but the first hop has 48 behind its DM-RS. Step 2 of clause 6.2.7
        # goes on to the next symbol with free elements: symbol 8, 2 of 12 with d = 6. The second
        # hop takes the 10 left there, 36 in symbols 9 to 11 and 4 of 12 with d = 3 in symbol 12.
        data, uci = self.elements((2, 7))
        m = uci_multiplexing.multiplex(data, uci, (2, 7), [7, 7], 5,
                                       uci_multiplexing.Counts(100, 0, 0, 0))
        expected = np.full((14, 12), -1)
        expected[3:7] = np.arange(48).reshape(4, 12)
        expected[8] = [48, 50, 51, 52, 53, 54, 49, 55, 56, 57, 58, 59]
        expected[9:12] = np.arange(60, 96).reshape(3, 12)
        expected[12, [0, 3, 6, 9]] = [96, 97, 98, 99]
        ack = m.final == uci_multiplexing.HARQ_ACK
        self.assertEqual(np.where(ack, m.order, -1).tolist(), expected.tolist())

    def test_alpha_limit(self):
        # alpha = 0.5: ACK from symbol 3 on: ceil(0.5*120) = 60; CSI part 1: 72 - 60 = 12.
        _, uci = self.elements((2, 11))
        counts = uci_multiplexing.coded_symbols((11, 11, 0), uci_multiplexing.Offsets(15, 18, 0, 0),
                                                [len(e) for e in uci], (2, 11), 100)
        self.assertEqual(counts, (60, 0, 12, 0))

    def test_code_block_size_includes_filler_bits(self):
        """G-FR1-A3-12: B = 2792 + 16, K_b = 10, Z = 288, so K_r = 2880 and 72 bits are fillers.
        2 bits with beta = 20 on 51*12*12 = 7344 elements: ceil(2*20*7344/2880) = 102."""
        grant = pusch.Grant(slot=8, rnti=1, data_scrambling_id=0, dmrs_scrambling_id=0,
                            prb=(tuple(range(51)),), qm=2, rate=Fraction(193, 1024),
                            offsets=uci_multiplexing.Offsets(11, 0, 0, 3))
        sent = pusch.transmit(grant, np.zeros(2792, dtype=np.uint8), harq_ack=(1, 0))
        self.assertEqual(sent.counts, (102, 102, 0, 0))

    @staticmethod
    def expected_counts(c, sizes, symbols, dmrs_symbols, code_block_bits):
        """(Q'_ACK, reserved, Q'_CSI-1, Q'_CSI-2) written from clause 6.3.2.4.1 once more, in
        integers: alpha in units of 1/20 and beta in units of 1/1000."""
        per_symbol = 12 * c["n_rb"]
        free = [l for l in range(symbols) if l not in dmrs_symbols]
        total = per_symbol * len(free)
        after = per_symbol * len([l for l in free if l > min(dmrs_symbols)])
        alpha = (10, 13, 16, 20)[c["alpha_scaling"]]

        def share(size, beta):
            check = 11 if size >= 20 else 6 if size >= 12 else 0
            numerator = (size + check) * round(1000 * float(beta)) * total
            return -(-numerator // (1000 * code_block_bits))

        o_ack, o_csi1, o_csi2 = sizes
        beta = BETA_OFFSET_HARQ_ACK[c["beta_offset_harq"]]
        ack = min(share(o_ack, beta), -(-alpha * after // 20)) if o_ack else 0
        reserved = min(share(2, beta), -(-alpha * after // 20)) if o_ack <= 2 else 0
        limit = -(-alpha * total // 20)
        csi1 = min(share(o_csi1, BETA_OFFSET_CSI[c["beta_offset_csi1"]]),
                   limit - max(reserved, ack)) if o_csi1 else 0
        csi2 = min(share(o_csi2, BETA_OFFSET_CSI[c["beta_offset_csi2"]]),
                   limit - csi1 - (ack if o_ack > 2 else 0)) if o_csi2 else 0
        return ack, reserved, csi1, csi2

    def test_stored_counts(self):
        """Q' of every stored case; which limits and CRC lengths occur is checked as well."""
        sizes_seen, limited = set(), set()
        for file_name in ("uci_mapping.vec", "pusch_uci.vec"):
            for name, c in stored(file_name).items():
                if file_name == "uci_mapping.vec":
                    sizes = tuple(c[f"{part}_bits"] for part in ("harq", "csi1", "csi2"))
                    mask, bits = c["dmrs_symbol_mask"], c["code_block_bits"]
                else:
                    sizes = tuple(len(c.get(part, ())) for part in ("harq", "csi1", "csi2"))
                    mask = c["dmrs_symbol_mask"] >> c["start_symbol"]
                    bits = c["code_blocks"] * c["z"] * (22 if c["base_graph"] == 1 else 10)
                    c = {**c, "n_rb": c["prb"].shape[1]}
                symbols = [l for l in range(14) if mask >> l & 1]
                counts = (c["q_harq"], c["q_harq_reserved"], c["q_csi1"], c["q_csi2"])
                self.assertEqual(counts, self.expected_counts(c, sizes, c["n_symbols"], symbols,
                                                              bits), name)
                unlimited = self.expected_counts({**c, "alpha_scaling": 3}, sizes, c["n_symbols"],
                                                 symbols, bits)
                sizes_seen.update(sizes)
                limited.update((c["alpha_scaling"], part) for part in range(4)
                               if counts[part] != unlimited[part])
        self.assertTrue({1, 2, 3, 11, 12, 19, 20} <= sizes_seen, sizes_seen)
        # alpha below 1 limits HARQ-ACK and CSI part 2 at every value, CSI part 1 at 0.65.
        self.assertTrue({(0, 0), (1, 0), (2, 0), (1, 2), (0, 3), (1, 3), (2, 3)} <= limited,
                        limited)

    def test_stored_mapping(self):
        """Elements of a part inside one symbol are every d-th free one; the totals are Q'."""
        cases = stored("uci_mapping.vec")
        self.assertGreater(len(cases), 350)
        seen = set()
        for name, c in cases.items():
            owner, before = c["owner"], c.get("owner_rate_matched", c["owner"])
            self.assertEqual("owner_rate_matched" in c, 0 < c["harq_bits"] <= 2, name)
            seen.add((c["qam_order"], c["freq_hopping"], min(c["harq_bits"], 3)))
            for value, count in ((3, c["q_harq"]), (4, c["q_csi1"])):
                self.assertEqual((owner == value).sum(), count, name)
            self.assertEqual((before == 2).sum(), c["n_ul_sch"], name)
            self.assertEqual((before == 5).sum(), c["q_csi2"], name)
            self.assertEqual((before == 3).sum(), c["q_harq"] if c["harq_bits"] > 2 else 0, name)
            changed = before != owner
            self.assertTrue((owner[changed] == 3).all() and changed.sum() ==
                            (c["q_harq"] if c["harq_bits"] <= 2 else 0), name)
            total = c["n_ul_sch"] + c["q_csi1"] + c["q_csi2"] + (before == 3).sum()
            symbols = [l for l in range(c["n_symbols"]) if not c["dmrs_symbol_mask"] >> l & 1]
            beside = 6 * (c["n_symbols"] - len(symbols)) * (c["n_cdm_groups_no_data"] == 1)
            self.assertEqual(total, c["n_rb"] * (12 * len(symbols) + beside), name)
            # HARQ-ACK of more than 2 bits is placed first, so its spacing shows directly.
            if c["harq_bits"] > 2 and "order" not in c:
                for l in symbols:
                    chosen = np.flatnonzero(owner[l] == 3)
                    if 1 < len(chosen) < 12 * c["n_rb"]:
                        spacing = 12 * c["n_rb"] // len(chosen)
                        self.assertEqual(chosen.tolist(), [j * spacing for j in range(len(chosen))])
        self.assertEqual(len(seen), 4 * 2 * 4)


class PuschReceiver(unittest.TestCase):
    """Undo every step of the stored PUSCH signals."""

    def check(self, name, c):
        qm, owner = c["qam_order"], c["owner"]
        grid = np.zeros(owner.shape, dtype=complex)
        self.assertEqual(grid.shape, (14, 12 * c["carrier_n_rb"]), name)
        grid[owner > 0] = c["re"]
        first_crb = c["bwp_start"] - c["offset_to_carrier"]
        hops, start = c["prb"], c["start_symbol"]
        first_length = c["n_symbols"] // 2 if len(hops) == 2 else c["n_symbols"]

        # Occupied elements, and the DM-RS against the unit channel.
        for l in range(14):
            row = np.zeros(grid.shape[1], dtype=bool)
            if start <= l < start + c["n_symbols"]:
                blocks = first_crb + hops[int(l >= start + first_length)].astype(int)
                row[(12 * blocks[:, None] + np.arange(12)).reshape(-1)] = True
            self.assertFalse(owner[l][~row].any(), name)
            if c["dmrs_symbol_mask"] >> l & 1:
                n_id, port = c["dmrs_scrambling_id"], c["dmrs_port"]
                c_init = ((2**17 * (14 * c["slot"] + l + 1) * (2 * n_id + 1) + 2 * n_id
                           + c["n_scid"]) % 2**31)
                offset = 12 * c["offset_to_carrier"]
                r = qpsk_reference(c_init, (grid.shape[1] + offset) // 2)
                k = np.flatnonzero(owner[l] == uci_multiplexing.DMRS)
                self.assertEqual(set((k % 2).tolist()), {port // 2}, name)
                expected = r[(k + offset) // 2] * (1 if port % 2 == 0 else 1 - 2 * (k // 2 % 2))
                gain = 10 ** (3 / 20) if c["n_cdm_groups_no_data"] == 2 else 1
                np.testing.assert_allclose(grid[l][k], gain * expected, atol=1e-6, err_msg=name)
            else:
                self.assertFalse((owner[l] == uci_multiplexing.DMRS).any(), name)

        # Scrambled bits, then the coded streams.
        data = owner > uci_multiplexing.DMRS
        bits = hard_bits(grid[data], qm)
        self.assertTrue(np.array_equal(bits, c["scrambled"]), name)
        sequence = gold(c["rnti"] * 2**15 + c["data_scrambling_id"], len(bits))
        plain = (bits ^ sequence).reshape(-1, qm)
        raw, sequence, kinds = bits.reshape(-1, qm), sequence.reshape(-1, qm), owner[data]
        for kind, part in ((3, "harq"), (4, "csi1"), (5, "csi2")):
            chosen = kinds == kind
            if part in c:
                self.check_uci(name, c[part], c[f"g_{part}"], plain[chosen], raw[chosen], qm,
                               punctured=kind == 5 and len(c.get("harq", ())) in (1, 2))
            else:
                self.assertFalse(chosen.any(), name)

        # UL-SCH: LLR 0 where HARQ-ACK has overwritten it.
        expected = c["g_ul_sch"].reshape(-1, qm)
        before = c.get("owner_rate_matched", owner)[data] == uci_multiplexing.UL_SCH
        kept = kinds[before] == uci_multiplexing.UL_SCH
        self.assertEqual(before.sum(), len(expected), name)
        self.assertTrue(np.array_equal(expected[kept], plain[before][kept]), name)
        llr = 20.0 * (1 - 2.0 * plain[before]) * kept[:, None]
        self.check_transport_block(name, c, llr.reshape(-1))

    def check_uci(self, name, payload, coded, plain, raw, qm, punctured):
        if not punctured:
            for row, code, scrambled in zip(plain, coded.reshape(-1, qm), raw):
                for i, value in enumerate(code.tolist()):
                    if value < 2:
                        self.assertEqual(row[i], value, name)
                    else:  # x is sent as 1, y repeats the bit before it
                        self.assertEqual(scrambled[i], 1 if value == 2 else scrambled[i - 1], name)
        size, length = len(payload), len(coded)
        if size <= 2:
            values = [*payload.tolist(), payload.sum() % 2]
            order = [0] if size == 1 else [0, 1, 2, 0, 1, 2]
            code_bits = coded.reshape(-1, qm)[:, :1 if size == 1 else 2].reshape(-1)
            self.assertEqual(code_bits.tolist(),
                             [values[order[i % len(order)]] for i in range(len(code_bits))], name)
            self.assertTrue((coded.reshape(-1, qm)[:, 2:] == 2).all(), name)
        elif size <= 11:
            matrix = np.array(SMALL_BLOCK_BASIS)[:, :size]
            words = (np.arange(2**size)[:, None] >> np.arange(size)) & 1
            codebook = 1.0 - 2.0 * (words @ matrix.T % 2)
            metric = codebook @ np.bincount(np.arange(length) % 32, 1.0 - 2.0 * coded, 32)
            self.assertEqual(words[int(np.argmax(metric))].tolist(), payload.tolist(), name)
        else:
            count = size + (6 if size <= 19 else 11)
            result = polar_sc.decode(20.0 * (1 - 2.0 * coded[:, None]), count,
                                     polar.uci_parameters(count, length))
            self.assertEqual(result.c[:size, 0].tolist(), payload.tolist(), name)

    def check_transport_block(self, name, c, llr):
        graph, z, blocks, qm = c["base_graph"], c["z"], c["code_blocks"], c["qam_order"]
        size = len(c["tb"]) + (24 if len(c["tb"]) > 3824 else 16)
        plan = segmentation.plan(size, graph)
        self.assertEqual((plan.blocks, plan.z), (blocks, z), name)
        n = ldpc.GRAPHS[graph][2] * z - 2 * z
        limit = min(n, int(Fraction(3 * c["tbs_lbrm"], 2 * blocks))) if c["tbs_lbrm"] else n
        null = np.zeros(n, dtype=bool)
        null[plan.k_prime - 2 * z:plan.k - 2 * z] = True
        symbols, position, bits = len(llr) // qm, 0, []
        for r in range(blocks):
            e = qm * (symbols // blocks + (r >= blocks - symbols % blocks))
            part = llr[position:position + e]
            position += e
            if r not in (0, blocks - 1) and blocks > 3:
                continue  # the first and the last block show the segmentation
            buffer = channel.ldpc_buffer(null, graph, z, limit, qm, [(c["rv"], part[:, None])])
            if c["rv"]:  # not decodable alone: these start in the parity bits
                coded = crc.attach(c["tb"], segmentation.transport_block_crc(len(c["tb"])))
                d, _ = ldpc.encode(graph, z, segmentation.segment(coded, graph)[1][r])
                sent = buffer[:, 0] != 0
                self.assertGreater(sent.sum(), min(e, limit) * 9 // 10, name)
                self.assertTrue(np.array_equal(buffer[sent, 0] < 0, d[:limit][sent] == 1), name)
                continue
            start = channel.ldpc_codeword_llr(buffer, null, graph, z)
            result = ldpc_bp.decode(ldpc_bp.active_rows(graph, z, start), z, start, 30)
            self.assertGreater(result.iterations[0], 0, name)
            bits.append((r, result.bits[:plan.k_prime, 0]))
        self.assertEqual(position, len(llr), name)
        step = plan.k_prime - (24 if blocks > 1 else 0)
        for r, decoded in bits:
            sent = c["tb"][r * step:(r + 1) * step]
            self.assertTrue(np.array_equal(decoded[:len(sent)], sent), name)
            if blocks > 1:
                self.assertTrue(polar_sc.crc_holds(decoded[:, None], "24B")[0], name)
            else:
                self.assertTrue(polar_sc.crc_holds(decoded[:, None],
                                                   "24A" if size > 3848 else "16")[0], name)

    def test_without_uci(self):
        for name, case in stored("pusch.vec").items():
            self.check(name, case)

    def test_with_uci(self):
        for name, case in stored("pusch_uci.vec").items():
            self.check(name, case)

    def test_one_and_two_bits_use_the_corners(self):
        """TS 38.212 5.3.3.1 and 5.3.3.2: the placeholders maximize the Euclidean distance, so both
        axes have the largest amplitude of TS 38.211 5.1. QPSK has no other points."""
        corners = {4: 3 / np.sqrt(10), 6: 7 / np.sqrt(42), 8: 15 / np.sqrt(170)}
        seen = set()
        for name, c in stored("pusch_uci.vec").items():
            owner, qm = c["owner"][c["owner"] > 0], c["qam_order"]
            for kind, part in ((3, "harq"), (4, "csi1"), (5, "csi2")):
                size = len(c.get(part, ()))
                if size in (1, 2) and qm in corners:
                    symbols = c["re"][owner == kind]
                    self.assertGreater(len(symbols), 0, name)
                    np.testing.assert_allclose(np.abs([symbols.real, symbols.imag]), corners[qm],
                                               rtol=0, atol=1e-6, err_msg=f"{name} {part}")
                    seen.add((qm, part, size))
        self.assertEqual(seen, {(qm, part, size) for qm in corners for part in ("harq", "csi1")
                                for size in (1, 2)})


class Pucch(unittest.TestCase):
    @staticmethod
    def byte(c_init, start):
        return int(gold(c_init, start + 8)[start:] @ (1 << np.arange(8)))

    def sequence(self, c, l, hop, m):
        """r of one symbol from the clause text: group, cyclic shift and Table 5.2.2.2-2."""
        n_id, slot = c["hopping_id"], c["slot"]
        group = n_id % 30
        if c["group_hopping"] == 1:
            group = (self.byte(n_id // 30, 16 * slot + 8 * hop) + group) % 30
        shift = (m + self.byte(n_id, 8 * (14 * slot + c["start_symbol"] + l))) % 12
        n = np.arange(12)
        return group, shift, np.exp(2j * np.pi * shift * n / 12
                                    + 1j * np.pi / 4 * np.array(LOW_PAPR_PHI[12][group]))

    def test_format_0(self):
        shifts = set()
        for name, c in stored("pucch.vec").items():
            if not name.startswith("f0/"):
                continue
            harq = c["harq"].tolist() if "harq" in c else []
            # TS 38.213: ACK/NACK are 6 apart (1 bit) or 3 apart in Gray order (2 bits); a positive
            # SR adds 3 or 1.
            m_cs = {0: 0, 1: 6 * sum(harq), 2: 3 * [[0, 0], [0, 1], [1, 1], [1, 0]].index(harq)
                    if len(harq) == 2 else 0}[len(harq)]
            m_cs += c["positive_sr"] * (0, 3, 1)[len(harq)]
            self.assertEqual(c["m_cs"], m_cs, name)
            shifts.add((len(harq), m_cs))
            for l, row in enumerate(c["re"]):
                group, shift, expected = self.sequence(c, l, l * c["freq_hopping"],
                                                       c["initial_cyclic_shift"] + m_cs)
                self.assertEqual((c["group"][l], c["shift"][l]), (group, shift), name)
                np.testing.assert_allclose(row, expected, atol=1e-6, err_msg=name)
        self.assertEqual(len(shifts), 1 + 4 + 8)

    def test_format_1(self):
        lengths = set()
        for name, c in stored("pucch.vec").items():
            if not name.startswith("f1/"):
                continue
            symbols, hopping = c["n_symbols"], c["freq_hopping"]
            lengths.add((symbols, hopping))
            bits = c["bits"]
            d = (1 - 2 * bits[0] + 1j * (1 - 2 * bits[-1])) / np.sqrt(2)
            edge = symbols // 2 if hopping else symbols
            for first, last, hop in ((0, edge, 0), (edge, symbols, 1)):
                for kind in (0, 1):
                    members = [l for l in range(first, last) if l % 2 == kind]
                    if not members:
                        continue
                    despread = np.array([c["re"][l] / self.sequence(
                        c, l, hop * hopping, c["initial_cyclic_shift"])[2] for l in members])
                    np.testing.assert_allclose(despread, despread[:, :1] * np.ones(12), atol=1e-6)
                    # Correlation with every orthogonal sequence: only the one in use answers.
                    for i, phi in enumerate(PUCCH1_SEQUENCES[len(members)]):
                        w = np.exp(2j * np.pi * np.array(phi) / len(members))
                        value = np.mean(despread[:, 0] * w.conj())
                        expected = (i == c["occ_index"]) * (d if kind else 1)
                        self.assertAlmostEqual(value, expected, places=5, msg=name)
        self.assertEqual(lengths, {(n, h) for n in range(4, 15) for h in (0, 1)})

    def test_format_2(self):
        for name, c in stored("pucch.vec").items():
            if not name.startswith("f2/"):
                continue
            pilots = np.arange(12 * c["n_rb"]) % 3 == 1
            for l, row in enumerate(c["re"]):
                n_id, crb = c["dmrs_scrambling_id"], int(c["crb"][l])
                c_init = (2**17 * (14 * c["slot"] + c["start_symbol"] + l + 1) * (2 * n_id + 1)
                          + 2 * n_id) % 2**31
                r = qpsk_reference(c_init, 4 * (crb + c["n_rb"]))[4 * crb:]
                np.testing.assert_allclose(row[pilots], r, atol=1e-6, err_msg=name)
            bits = hard_bits(c["re"][:, ~pilots].reshape(-1).astype(complex), 2)
            self.assertEqual(len(bits), 16 * c["n_symbols"] * c["n_rb"], name)
            coded = bits ^ gold(c["rnti"] * 2**15 + c["data_scrambling_id"], len(bits))
            self.assertTrue(np.array_equal(coded, c["coded"]), name)
            self.assertEqual(len(c["uci"]), c["harq_bits"] + c["sr_bits"] + c["csi1_bits"], name)
            PuschReceiver().check_uci(name, c["uci"], coded, None, None, 2, punctured=True)

    def test_rejects(self):
        self.assertRaises(ValueError, pucch.format_0_shift, (), False)
        self.assertRaises(IndexError, pucch.format_1, 0, 0, 4, True, 0, 0, 0, 1, (0,))


class Prach(unittest.TestCase):
    def test_occasions_by_hand(self):
        """Slot 19 starts at 0.5 ms = 11520 samples. Format A2 in symbol 9: 66 + 768 samples of
        symbol 0 and eight times 54 + 768; prefix 288 kappa = 216 samples. Format B4 starts at 0.5
        ms and gets 16 kappa more: 351 + 12 samples."""
        self.assertEqual(prach.occasions(100, 23040000), [(19, 9, 18930, 216, 3072)])
        self.assertEqual(prach.occasions(159, 23040000), [(19, 0, 11520, 363, 9216)])
        self.assertEqual(prach.occasions(159, 46080000), [(19, 0, 23040, 726, 18432)])
        # Two slots per subframe, the first one at time 0: also 16 kappa longer.
        self.assertEqual(prach.occasions(161, 23040000), [(18, 0, 0, 363, 9216),
                                                          (19, 0, 11520, 363, 9216)])
        # Three occasions of four symbols from symbol 0 on: symbol 4 starts 834 + 3*822 = 3300 and
        # symbol 8 834 + 7*822 = 6588 samples after the slot; only the first is longer.
        self.assertEqual(prach.occasions(101, 23040000), [
            (19, 0, 11520, 228, 3072), (19, 4, 14820, 216, 3072), (19, 8, 18108, 216, 3072)])
        self.assertEqual(prach.first_subcarrier(51, 0, 0, 4, 0), 48 - 306 + 2)

    def test_occasions_fill_their_symbols(self):
        """Table 6.3.3.2-3: an occasion ends where its last symbol ends (A2) or before it (B4)."""
        for index, (name, *_) in PRACH_CONFIGURATIONS_TDD:
            if name in ("A2", "B4"):
                for o in prach.occasions(index, 23040000):
                    symbols = 4 if name == "A2" else 12
                    span = symbols * 822 + 12 * (o.symbol == 0)
                    used = o.prefix + o.useful
                    self.assertTrue(used == span if name == "A2" else used < span, (index, o))

    def test_stored_samples(self):
        for name, c in stored("prach.vec").items():
            if name.startswith("occasions/"):
                continue
            size, cp = c["sample_rate_hz"] // 30000, c["cp"]
            samples = c["samples"].astype(complex)
            self.assertEqual(len(samples), cp + c["useful"], name)
            body = samples[cp:].reshape(-1, size)
            self.assertEqual(len(body), {9: 4, 0: 12, 2: 12}[c["start_symbol"]], name)
            self.assertTrue(np.array_equal(samples[:cp], samples[size:size + cp]), name)
            u, shift, n = c["u"], c["c_v"], np.arange(139)
            x = np.exp(-1j * np.pi * ((u * n * (n + 1)) % 278) / 139)
            y = np.fft.fft(np.roll(x, -shift)) / np.sqrt(139)
            expected = np.zeros(size, dtype=complex)
            expected[(c["first_subcarrier"] + n) % size] = y
            for repetition in body:
                np.testing.assert_allclose(np.fft.fft(repetition) / size, expected, atol=1e-6,
                                           err_msg=name)
            edge = 12 * (c["bwp_start"] - c["offset_to_carrier"] + c["freq_start_rb"]
                         + 12 * c["fd_occasion"]) - 6 * c["carrier_n_rb"]
            self.assertEqual(c["first_subcarrier"], edge + 2, name)
            self.assertLessEqual(edge + 144, 6 * c["carrier_n_rb"], name)


if __name__ == "__main__":
    unittest.main()
