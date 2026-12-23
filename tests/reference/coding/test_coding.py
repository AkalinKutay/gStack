#!/usr/bin/env python3
"""Checks of the coding model against published values and defining properties of the codes."""

import binascii
import pathlib
import sys
import unittest
from fractions import Fraction

import numpy as np

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1]))

from coding import (crc, ldpc, ldpc_rate_match, polar, segmentation, shared_channel, small_block,
                    tbs)
from coding.frc_38104 import FRC
from coding.tables_38212 import BASE_GRAPH_1, BASE_GRAPH_2, LIFTING_SIZES
from common import compare_sionna, driver, stimulus, vecfile


def stored(name):
    return vecfile.read(driver.VECTORS / "coding" / name).items()


def as_integer(bits):
    return int("".join(map(str, np.asarray(bits).tolist())), 2)


# Generators of TS 38.212 clause 5.1 in hexadecimal, D^L included.
GENERATORS = {"24A": 0x1864CFB, "24B": 0x1800063, "24C": 0x1B2B117, "16": 0x11021, "11": 0xE21,
              "6": 0x61}


def long_division(value, generator):
    while value.bit_length() >= generator.bit_length():
        value ^= generator << (value.bit_length() - generator.bit_length())
    return value


class Crc(unittest.TestCase):
    def test_published_check_values(self):
        """CRC of the ASCII digits 123456789: https://reveng.sourceforge.io/crc-catalogue/
        (CRC-24/LTE-A, CRC-24/LTE-B and CRC-16/XMODEM have the 24A, 24B and 16 generators)."""
        digits = np.unpackbits(np.frombuffer(b"123456789", dtype=np.uint8))
        self.assertEqual(crc.remainder(digits, "24A"), 0xCDE703)
        self.assertEqual(crc.remainder(digits, "24B"), 0x23EF52)
        self.assertEqual(crc.remainder(digits, "16"), 0x31C3)

    def test_crc16_against_standard_library(self):
        for size in (1, 7, 64, 333):
            bits = stimulus.bits(f"crc16/{size}", 8 * size)
            self.assertEqual(crc.remainder(bits, "16"),
                             binascii.crc_hqx(np.packbits(bits).tobytes(), 0))

    def test_generators(self):
        """A single one gives D^L mod g(D), the generator without its leading term."""
        self.assertEqual(set(crc.POLYNOMIALS), set(GENERATORS))
        for name, generator in GENERATORS.items():
            self.assertEqual(crc.length(name), generator.bit_length() - 1)
            self.assertEqual(crc.remainder([1], name), generator ^ 1 << crc.length(name), name)

    def test_codewords_are_multiples_of_the_generator(self):
        for name, generator in GENERATORS.items():
            for size in (1, 5, 40, 700):
                value = as_integer(crc.attach(stimulus.bits(f"{name}/{size}", size), name))
                self.assertEqual(long_division(value, generator), 0)

    def test_stored_vectors(self):
        for name, case in stored("crc.vec"):
            generator, length = GENERATORS[name.split("/")[0][3:].upper()], case["crc_length"]
            self.assertEqual(case["poly"], generator ^ 1 << length, name)
            self.assertEqual(long_division(as_integer(case["bits"]) << length, generator),
                             case["crc"], name)


class FixedReferenceChannels(unittest.TestCase):
    """TS 38.104 V17.23.0 Annex A prints the results of TS 38.214 5.1.3.2 and TS 38.212 5.2.2."""

    # The channels quoted in docs/phy.md 5.2.
    QUOTED = {"A3-11": 1320, "A3-12": 2792, "A3-13": 5768, "A4-11": 8968, "A4-12": 18960,
              "A4-13": 38936, "A5-12": 24576, "A5-13": 50184, "A9-3": 18432, "A9-4": 81976}

    def test_all_channels(self):
        self.assertEqual(len(FRC), 95)
        for row in FRC:
            with self.subTest(row["name"]):
                rate = tbs.code_rate(row["rate_x1024"])
                # The DM-RS symbols carry no data, so N_RE counts the listed data symbols only.
                n_re = tbs.resource_elements(row["symbols"], 0, 0, row["n_prb"]) * row["tboms_slots"]
                size = tbs.transport_block_size(n_re, rate, row["qm"], row["layers"])
                self.assertEqual(size, row["payload"])
                self.assertEqual(n_re * row["qm"] * row["layers"], row["bits"])
                check = segmentation.transport_block_crc(size)
                self.assertEqual(crc.length(check), row["tb_crc"])
                plan = segmentation.plan(size + crc.length(check),
                                         segmentation.base_graph(size, rate))
                self.assertEqual((plan.blocks, plan.k_prime), (row["code_blocks"], row["cb_size"]))

    def test_quoted_channels(self):
        rows = {row["name"]: row["payload"] for row in FRC}
        for name, payload in self.QUOTED.items():
            self.assertEqual(rows[f"G-FR1-{name}"], payload)


class Segmentation(unittest.TestCase):
    def test_base_graph_limits(self):
        cases = ((292, "0.95", 2), (293, "0.67", 2), (293, "0.671", 1), (3824, "0.67", 2),
                 (3825, "0.67", 1), (3825, "0.25", 2), (100000, "0.25", 2), (100000, "0.251", 1))
        for size, rate, expected in cases:
            self.assertEqual(segmentation.base_graph(size, Fraction(rate)), expected, (size, rate))

    def test_transport_block_crc(self):
        """Clause 6.2.1: 24 bits only if A > 3824."""
        checks = [segmentation.transport_block_crc(size) for size in (24, 3824, 3825, 3840)]
        self.assertEqual(checks, ["16", "16", "24A", "24A"])

    def test_plan_limits(self):
        self.assertEqual(segmentation.plan(8448, 1)[1:], (1, 8448, 8448, 384, 0))
        self.assertEqual(segmentation.plan(3840, 2)[1:], (1, 3840, 3840, 384, 0))
        self.assertEqual(segmentation.plan(8450, 1).blocks, 2)
        self.assertEqual(segmentation.plan(2 * 8424, 1)[1:], (2, 8448, 8448, 384, 0))
        for b, k_b in ((192, 6), (193, 8), (560, 8), (561, 9), (640, 9), (641, 10)):
            plan = segmentation.plan(b, 2)
            z_below = max((z for sizes in LIFTING_SIZES for z in sizes if z < plan.z))
            self.assertTrue(k_b * z_below < b <= k_b * plan.z, b)

    def test_blocks_reassemble(self):
        bits = stimulus.bits("segment", 38936 + 24)
        plan, blocks = segmentation.segment(bits, 1)
        self.assertEqual(blocks.shape, (5, plan.k_prime))
        self.assertTrue(np.array_equal(blocks[:, :-24].reshape(-1), bits))
        for block in blocks:
            self.assertEqual(crc.remainder(block, "24B"), 0)


class Ldpc(unittest.TestCase):
    def test_table_structure(self):
        """Set i_LS holds a*2^j up to 384 for the i-th a of 2, 3, 5, 7, 9, 11, 13, 15."""
        self.assertEqual(list(LIFTING_SIZES), [
            tuple(a << j for j in range(8) if a << j <= 384) for a in (2, 3, 5, 7, 9, 11, 13, 15)])
        self.assertEqual((len(BASE_GRAPH_1), len(BASE_GRAPH_2)), (316, 197))
        for graph in (BASE_GRAPH_1, BASE_GRAPH_2):
            for _, _, values in graph:
                for sizes, value in zip(LIFTING_SIZES, values):
                    self.assertLess(value, max(sizes))

    def test_tables_equal_sionna(self):
        for graph in (1, 2):
            rows = [[row, column, *values] for row, column, values in ldpc.GRAPHS[graph][0]]
            self.assertEqual(compare_sionna.table_digest(rows),
                             compare_sionna.recorded_digest(f"base_graph_{graph}"))

    def test_shift_direction(self):
        """I(1) for Z = 3 is the identity shifted right: rows 010, 001, 100."""
        matrix = np.array([ldpc.rotate(column, 1) for column in np.eye(3, dtype=np.uint8)]).T
        self.assertEqual(matrix.tolist(), [[0, 1, 0], [0, 0, 1], [1, 0, 0]])

    def test_stored_codewords_satisfy_every_parity_check(self):
        seen = set()
        for name, case in stored("ldpc_encode.vec"):
            graph, z, filler = case["base_graph"], case["z"], case["filler"]
            seen.add((graph, z))
            info = np.concatenate([case["info"], np.zeros(filler, dtype=np.uint8)])
            self.assertTrue(np.array_equal(info[2 * z:], case["d"][:len(info) - 2 * z]), name)
            full = np.concatenate([info[:2 * z], case["d"]])
            self.assertFalse(ldpc.check(graph, z, full).any(), name)
        self.assertEqual(len(seen), 102)

    def test_check_detects_errors(self):
        word = ldpc.codeword(1, 8, stimulus.bits("detect", 176))
        for position in range(0, len(word), 29):
            damaged = word.copy()
            damaged[position] ^= 1
            self.assertTrue(ldpc.check(1, 8, damaged).any())


class LdpcRateMatch(unittest.TestCase):
    def test_start_positions(self):
        for graph, columns, expected in ((1, 66, (0, 17, 33, 56)), (2, 50, (0, 13, 25, 43))):
            for z in (2, 13, 384):
                self.assertEqual(tuple(ldpc_rate_match.start_position(graph, z, columns * z, rv) // z
                                       for rv in range(4)), expected)

    def test_start_positions_in_a_limited_buffer(self):
        """k0/Z = floor(factor*N_cb / (66*Z)): 17*14189/25344 = 9.5, 33: 18.5, 56: 31.4;
        floor(factor*N_cb / (50*Z)): 13*9000/19200 = 6.1, 25: 11.7, 43: 20.2."""
        for graph, n_cb, expected in ((1, 14189, (0, 9, 18, 31)), (2, 9000, (0, 6, 11, 20))):
            starts = [ldpc_rate_match.start_position(graph, 384, n_cb, rv) for rv in range(4)]
            self.assertEqual(starts, [384 * block for block in expected])

    def test_output_lengths(self):
        for g, layers, qm, blocks in ((122112, 1, 8, 10), (20736, 1, 6, 2), (61056, 2, 2, 4),
                                      (1000, 1, 2, 3)):
            lengths = ldpc_rate_match.output_lengths(g, layers, qm, blocks)
            self.assertEqual(sum(lengths), g)
            self.assertEqual(lengths, sorted(lengths))
            self.assertLessEqual(lengths[-1] - lengths[0], layers * qm)
            self.assertFalse(any(e % (layers * qm) for e in lengths))

    def test_stored_vectors_recover_the_buffer(self):
        """Undo the interleaver as a Q_m x E/Q_m matrix and place the bits back."""
        for name, case in stored("ldpc_rate_match.vec"):
            e_bits = case["f"].reshape(-1, case["qm"]).T.reshape(-1)
            usable = np.ones(case["n_cb"], dtype=bool)
            usable[case["null_begin"]:case["null_end"]] = False
            order = (case["k0"] + np.arange(case["n_cb"])) % case["n_cb"]
            order = order[usable[order]]
            positions = order[np.arange(len(e_bits)) % len(order)]
            self.assertTrue(np.array_equal(case["d"][positions], e_bits), name)
            self.assertTrue(np.array_equal(np.bincount(positions, minlength=case["n_cb"]),
                                           case["hits"]), name)
            self.assertFalse(case["d"][case["null_begin"]:case["null_end"]].any())

    def test_limited_buffer(self):
        """docs/phy.md 4.1: 106 PRB, one layer, Q_m = 8."""
        size = tbs.tbs_lbrm(106, 1, 8)
        self.assertEqual(size, 122976)
        self.assertEqual(ldpc_rate_match.circular_buffer_size(66 * 384, size, 13), 14189)


class SharedChannel(unittest.TestCase):
    # name: (A, base graph, C, K', Z, filler bits), by hand from clauses 6.2.1, 6.2.2 and 5.2.2
    LAYOUTS = {
        "allocation/bg2_kb6_largest": (176, 2, 1, 192, 32, 128),   # 192/6 = 32
        "allocation/bg2_kb8": (320, 2, 1, 336, 44, 104),           # 336/8 = 42
        "allocation/bg2_kb8_largest": (528, 2, 1, 544, 72, 176),   # 544/8 = 68
        "allocation/bg2_kb9_smallest": (552, 2, 1, 568, 64, 72),   # 568/9 = 63.1
        "allocation/bg2_kb9": (576, 2, 1, 592, 72, 128),           # 592/9 = 65.8
        "allocation/bg2_kb9_largest": (608, 2, 1, 624, 72, 96),    # 624/9 = 69.3
        "allocation/bg2_high_rate_largest": (288, 2, 1, 304, 40, 96),
        "allocation/bg1_smallest": (304, 1, 1, 320, 15, 10),       # 320/22 = 14.5
        "allocation/bg2_largest_crc16": (3824, 2, 1, 3840, 384, 0),
        "allocation/bg1_largest_crc16": (3824, 1, 1, 3840, 176, 32),
        "allocation/bg1_one_block_largest": (8192, 1, 1, 8216, 384, 232),
        "allocation/bg1_two_blocks_smallest": (8456, 1, 2, 4264, 208, 312),  # (8480 + 48)/2
        "edge/bg2_two_blocks_quarter_rate": (3840, 2, 2, 1956, 208, 124),    # (3864 + 48)/2
    }

    def test_layouts(self):
        cases = dict(stored("shared_channel.vec"))
        fields = ("tb_bits", "base_graph", "code_blocks", "k_prime", "z", "filler")
        for name, expected in self.LAYOUTS.items():
            self.assertEqual(tuple(cases[name][field] for field in fields), expected, name)

    def test_first_transmission_starts_with_the_systematic_bits(self):
        for name, case in stored("shared_channel.vec"):
            size, z, k_prime = case["tb_bits"], case["z"], case["k_prime"]
            coded = crc.attach(case["tb"], segmentation.transport_block_crc(size))
            _, blocks = segmentation.segment(coded, case["base_graph"])
            count = min(int(case["e"][0]), k_prime - 2 * z)
            first = case["g_rv0"][:case["e"][0]].reshape(-1, case["qm"]).T.reshape(-1)
            self.assertTrue(np.array_equal(first[:count], blocks[0][2 * z:2 * z + count]), name)

    def test_coverage(self):
        cases = [case for _, case in stored("shared_channel.vec")]
        self.assertEqual({case["base_graph"] for case in cases}, {1, 2})
        self.assertEqual({case["qm"] for case in cases}, {2, 4, 6, 8})
        self.assertTrue(any(case["n_cb"] < 66 * case["z"] and case["base_graph"] == 1
                            for case in cases))
        self.assertTrue(any(case["code_blocks"] > 1 and case["base_graph"] == 2 for case in cases))
        self.assertEqual(max(case["code_blocks"] for case in cases), 14)


class Polar(unittest.TestCase):
    def test_code_length(self):
        """N from clause 5.3.1 worked by hand."""
        for k, e, n_max, expected in (
                (56, 864, 9, 9),    # PBCH: n1 = 10, n2 = 9
                (63, 108, 9, 7),    # K/E = 0.583 is not below 9/16
                (60, 72, 9, 7),
                (36, 72, 9, 6),     # E = 9/8 * 64 and K/E = 1/2: one step down
                (36, 73, 9, 7),
                (80, 144, 10, 7),   # E = 9/8 * 128 and K/E = 5/9
                (81, 144, 10, 8),   # K/E = 9/16 is not below 9/16
                (18, 32, 10, 5),
                (18, 8192, 10, 8),  # limited by the lowest rate 1/8
                (864, 8192, 10, 10)):
            self.assertEqual(polar.code_exponent(k, e, n_max), expected, (k, e))

    def test_sequence_equals_sionna(self):
        self.assertEqual(compare_sionna.table_digest(polar.POLAR_SEQUENCE),
                         compare_sionna.recorded_digest("polar_sequence"))

    def test_input_interleaver_follows_the_crc(self):
        """Table 5.3.1.1-1 distributes the CRC24C: every parity bit comes right after the last of
        the 140 information bits it depends on, and these are in ascending order."""
        order = []
        for bit in range(24):
            order += [i for i in range(140) if i not in order
                      and long_division(1 << 24 + 139 - i, GENERATORS["24C"]) >> 23 - bit & 1]
            order.append(140 + bit)
        self.assertEqual(polar.POLAR_INTERLEAVER, order)

    def test_sub_block_pattern(self):
        """Table 5.4.1.1-1: the middle half alternates between sub-blocks 8..15 and 16..23."""
        middle = [block for i in range(8) for block in (8 + i, 16 + i)]
        self.assertEqual(polar.POLAR_SUB_BLOCK,
                         [0, 1, 2, 4, 3, 5, 6, 7, *middle, 24, 25, 26, 28, 27, 29, 30, 31])

    def test_stored_tables(self):
        tables = dict(stored("polar.vec"))["tables"]
        self.assertEqual(tables["sequence"].tolist(), polar.POLAR_SEQUENCE)
        self.assertEqual(tables["input_interleaver"].tolist(), polar.POLAR_INTERLEAVER)
        self.assertEqual(tables["sub_block"].tolist(), polar.POLAR_SUB_BLOCK)

    def test_input_interleaver(self):
        """All entries of the table are used for K = 164; shorter inputs keep a permutation."""
        for k in (36, 56, 100, 164):
            order = polar.interleave_input(np.arange(k), 1)
            self.assertEqual(sorted(order.tolist()), list(range(k)))

    def stored_blocks(self):
        return ((name, case) for name, case in stored("polar.vec") if name != "tables")

    def test_stored_crc(self):
        for name, case in self.stored_blocks():
            kind = name.split("/")[0]
            check = ("6" if case["k"] <= 25 else "11") if kind == "uci" else "24C"
            word = as_integer(case["c"])
            if kind == "pdcch":  # 24 ones in front, clause 7.3.2
                word |= (1 << 24) - 1 << case["k"]
            self.assertEqual(case["crc_length"], crc.length(check), name)
            self.assertEqual(long_division(word, GENERATORS[check]), 0, name)

    def test_stored_rate_matching(self):
        """Information set and output bits from the text of clauses 5.4.1.1-5.4.1.3 in integers."""
        tables, seen = dict(stored("polar.vec"))["tables"], set()
        for name, case in self.stored_blocks():
            k, e, n = case["k"], case["e"], case["n"]
            size = n // 32
            index = tables["sub_block"].astype(int).repeat(size) * size + np.arange(n) % size
            y, frozen = case["d"][index], np.zeros(n, dtype=bool)
            if e >= n:
                kind, sent = "repetition", np.tile(y, e // n + 1)[:e]
            elif 16 * k <= 7 * e:
                kind, sent = "puncturing", y[n - e:]
                frozen[index[:n - e]] = True
                limit = (3 * n - 2 * e, 4) if 4 * e >= 3 * n else (9 * n - 4 * e, 16)
                frozen[:-(-limit[0] // limit[1])] = True
            else:
                kind, sent = "shortening", y[:e]
                frozen[index[e:]] = True
            seen.add((n, kind))
            usable = [q for q in tables["sequence"].tolist() if q < n and not frozen[q]]
            self.assertEqual(sorted(usable[-(k + case["n_pc"]):]), case["info_set"].tolist(), name)
            if case["i_bil"]:  # row and column of every bit in the triangle
                side = 1
                while side * (side + 1) // 2 < e:
                    side += 1
                places = [(j, i) for i in range(side) for j in range(side - i)][:e]
                sent = sent[sorted(range(e), key=places.__getitem__)]
            self.assertTrue(np.array_equal(sent, case["f"]), name)
        for n in (128, 256, 512, 1024):
            for kind in ("repetition", "puncturing", "shortening"):
                self.assertIn((n, kind), seen)

    def test_stored_codewords(self):
        for name, case in self.stored_blocks():
            k, e, n = case["k"], case["e"], case["n"]
            info, u, d = set(case["info_set"].tolist()), case["u"], case["d"]
            self.assertEqual(len(info), k + case["n_pc"], name)
            self.assertFalse(any(u[i] for i in range(n) if i not in info), name)
            # G_N is its own inverse over GF(2); evaluated here with butterflies.
            x, step = d.copy(), 1
            while step < n:
                x = x.reshape(-1, 2, step)
                x[:, 0] ^= x[:, 1]
                x = x.reshape(-1)
                step *= 2
            self.assertTrue(np.array_equal(x, u), name)
            # Shortened bits are not sent because they are known to be zero.
            if e < n and 16 * k > 7 * e:
                index = polar.sub_block_index(n)
                self.assertFalse(d[index[e:]].any(), name)

    def test_parity_check_bits(self):
        """u_n at a parity position is the sum of the information bits at distance 5, 10, .."""
        checked = 0
        for name, case in self.stored_blocks():
            if not case["n_pc"]:
                continue
            parity, info = set(case["parity_set"].tolist()), set(case["info_set"].tolist())
            self.assertEqual(len(parity), 3)
            self.assertEqual(case["n_pc_wm"], int(case["e"] - case["k"] + 3 > 192))
            for position in parity:
                total = sum(int(case["u"][i]) for i in range(position % 5, position, 5)
                            if i in info and i not in parity)
                self.assertEqual(int(case["u"][position]), total % 2, name)
                checked += 1
        self.assertGreater(checked, 100)

    def test_parity_check_position_of_minimum_row_weight(self):
        for k, e in ((18, 208), (22, 256), (25, 1024), (25, 8192)):
            n = polar.code_exponent(k, e, 10)
            chosen, parity = polar.bit_sets(2**n, k, e, 3, 1)
            ascending = [q for q in polar.POLAR_SEQUENCE if q in chosen]
            weights = polar.generator(n).sum(axis=1)
            lightest = min(weights[q] for q in ascending[3:])
            candidates = [q for q in ascending[3:] if weights[q] == lightest]
            self.assertEqual(parity, {*ascending[:2], candidates[-1]})

    def test_output_interleaver(self):
        """E = 8 in a triangle of side 4, written by rows and read by columns."""
        self.assertEqual(polar.interleave_output(np.arange(8)).tolist(), [0, 4, 7, 1, 5, 2, 6, 3])

    def test_stored_uci(self):
        for name, case in stored("uci_polar.vec"):
            size, blocks = case["a_bits"], case["code_blocks"]
            expected = 2 if (size >= 360 and case["e_uci"] >= 1088) or size >= 1013 else 1
            self.assertEqual(blocks, expected, name)
            check = "6" if size <= 19 else "11"
            payload = np.concatenate([c[:-crc.length(check)] for c in case["c"]])
            self.assertTrue(np.array_equal(payload[len(payload) - size:], case["a"]), name)
            self.assertFalse(payload[:len(payload) - size].any(), name)
            for c in case["c"]:
                self.assertEqual(crc.remainder(c, check), 0, name)


class SmallBlock(unittest.TestCase):
    # Table 5.3.3.3-1 as printed: M_i,0 .. M_i,10 for i = 0..31.
    BASIS = """
        11000000001 11100000011 10010010111 10110000101 11110001001 11001011101 10101010111
        10011001101 11011001011 10111010011 10100111011 11100110101 10010101111 11010101011
        10001101001 11001111011 11101110010 10011100100 11011111000 10000110000 10100010001
        11010000011 10001001101 11101000111 11111011110 11000111001 10110100110 11110101110
        10101110100 10111111100 11111111111 10000000000
    """.split()

    def test_basis(self):
        """The code word of a single one is a column of the table; larger K only add columns."""
        cases = dict(stored("small_block.vec"))
        for k in range(3, 12):
            for column in range(k):
                self.assertEqual("".join(map(str, cases[f"k{k}/all"]["d"][1 << column])),
                                 "".join(row[column] for row in self.BASIS))

    def test_code_is_linear_and_separates_words(self):
        for k in range(3, 12):
            case = dict(stored("small_block.vec"))[f"k{k}/all"]
            d = case["d"]
            for w in range(2**k):
                low = w & -w
                self.assertTrue(np.array_equal(d[w], d[low] ^ d[w ^ low]))
            weights = d[1:].sum(axis=1)
            # The first six columns span the first-order Reed-Muller code of length 32.
            self.assertGreaterEqual(int(weights.min()), 16 if k <= 6 else 8, k)

    def test_one_and_two_bits(self):
        self.assertEqual(small_block.encode_one(1, 6).tolist(), [1, 3, 2, 2, 2, 2])
        self.assertEqual(small_block.encode_one(0, 1).tolist(), [0])
        self.assertEqual(small_block.encode_two(1, 0, 2).tolist(), [1, 0, 1, 1, 0, 1])
        self.assertEqual(small_block.encode_two(1, 0, 4).tolist(),
                         [1, 0, 2, 2, 1, 1, 2, 2, 0, 1, 2, 2])


if __name__ == "__main__":
    unittest.main()
