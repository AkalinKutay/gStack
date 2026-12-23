#!/usr/bin/env python3
"""Checks of the sequence model against hand-computed values and defining properties."""

import functools
import pathlib
import sys
import unittest

import numpy as np

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1]))

from common import driver, vecfile
from sequences import gold, low_papr, reference_signals, sync, zadoff_chu


def stored(name):
    return vecfile.read(driver.VECTORS / "sequences" / name)


class Gold(unittest.TestCase):
    @staticmethod
    def shift_register(c_init, length):
        """c(n) with both generators as 31-bit registers whose bit i is x(n+i)."""
        x1, x2, output = 1, c_init, []
        for n in range(1600 + length):
            if n >= 1600:
                output.append((x1 ^ x2) & 1)
            x1 = x1 >> 1 | ((x1 >> 3 ^ x1) & 1) << 30
            x2 = x2 >> 1 | ((x2 >> 3 ^ x2 >> 2 ^ x2 >> 1 ^ x2) & 1) << 30
        return output

    def test_stored_sequences(self):
        for name, case in stored("gold.vec").items():
            end = case["start"] + len(case["c"])
            self.assertEqual(self.shift_register(case["c_init"], end)[case["start"]:],
                             case["c"].tolist(), name)

    def test_linear_in_the_initial_state(self):
        cases = stored("gold.vec")
        zero = cases["init_00000000"]["c"][:256]
        units = [cases[f"unit_{bit}"]["c"] ^ zero for bit in range(31)]
        for name, case in cases.items():
            if name.startswith("init_"):
                parts = [units[bit] for bit in range(31) if case["c_init"] >> bit & 1]
                self.assertTrue(np.array_equal(functools.reduce(np.bitwise_xor, parts, zero),
                                               case["c"][:256]), name)


class Synchronization(unittest.TestCase):
    def setUp(self):
        self.case = stored("sync.vec")["all"]

    def test_first_pss_values(self):
        """x(0..10) = 0 1 1 0 1 1 1 1 0 0 1 from x(i+7) = x(i+4) + x(i)."""
        self.assertEqual(self.case["pss"][0][:11].tolist(), [1, -1, -1, 1, -1, -1, -1, -1, 1, 1, -1])
        for n_id_2 in (1, 2):
            self.assertTrue(np.array_equal(self.case["pss"][n_id_2],
                                           np.roll(self.case["pss"][0], -43 * n_id_2)))

    def test_first_sss_values(self):
        """N_ID = 0: x0 = 1 0 0 0 0 0 0 1 0 0 1 and x1 = 1 0 0 0 0 0 0 1 0 0 0."""
        self.assertEqual(self.case["sss"][0][0][:11].tolist(), [1, 1, 1, 1, 1, 1, 1, 1, 1, 1, -1])

    def test_sss_shifts(self):
        """m0 by hand for the nine pairs of N_ID_1 div 112 and N_ID_2; m1 = N_ID_1 mod 112."""
        x0, x1 = [1, 0, 0, 0, 0, 0, 0], [1, 0, 0, 0, 0, 0, 0]
        for i in range(120):
            x0.append(x0[i + 4] ^ x0[i])
            x1.append(x1[i + 1] ^ x1[i])
        m0 = ((0, 5, 10), (15, 20, 25), (30, 35, 40))
        for n_id_1 in range(336):
            for n_id_2 in range(3):
                bits = (np.roll(x0, -m0[n_id_1 // 112][n_id_2]) ^ np.roll(x1, -(n_id_1 % 112)))
                self.assertTrue(np.array_equal(self.case["sss"][n_id_1][n_id_2], 1 - 2 * bits))

    def test_periodic_autocorrelation(self):
        for sequence in (self.case["pss"][0], 1 - 2 * np.array(sync.SSS_X0),
                         1 - 2 * np.array(sync.SSS_X1)):
            values = sequence.astype(int)
            for shift in range(1, 127):
                self.assertEqual(int(values @ np.roll(values, shift)), -1)

    def test_identities_are_distinct(self):
        self.assertEqual(self.case["sss"].shape, (336, 3, 127))
        self.assertEqual(len({row.tobytes() for row in self.case["sss"].reshape(-1, 127)}), 1008)


class LowPapr(unittest.TestCase):
    # Tables 5.2.2.2-1 to -4, read from the text of TS 38.211 V15.8.0 (the model has V17.11.0).
    # Line u holds phi(n) for M_ZC = 6, 12, 18 and 24; digit d stands for phi = 2d - 3.
    PHI = """
        013310 020003012220 131032013011222111 103132312010123010333000
        031130 032023112333 303123010010321303 103220200201130333023300
        000320 033203123030 032113012222213101 100211023101102232011300
        222310 001333030210 003332023320031012 203101332122301000130100
        222013 011232212102 221101200020112132 130013112323110232102100
        021000 003200013123 302231211022133031 012002203110232101020000
        023000 213111012220 031232012202331000 032312020210100001112200
        012021 103100012120 220332303122120013 023121303101031110110330
        010200 013201032332 020020032010001223 020311103210123121200000
        002030 011001032310 313200120033323030 221012202120300310230200
        023200 030330113320 000203223002313003 000130323201102232103230
        010220 010110331120 003331101113200131 031321113322233200120230
        223103 013001021033 010022101011331323 303102321101303113300300
        223313 021133011010 220000230332013102 031313322023030012301100
        222031 230233321213 031010220011302322 020113230213310301100030
        222130 023110011320 320203310010030123 011020011312132013221100
        011131 111120133102 010102301333210310 002133012112211302021110
        001210 122123311020 013313101210111332 313120220030111110012200
        000201 023311033030 020113200010022211 020200202000002002202200
        022010 003013331020 333010131210200133 003321112012130101120310
        030220 323230123210 022022301013031110 001110210130203033211200
        020001 032302222303 201033102001012333 312130223103203111120000
        220323 033310010230 002112201333313232 020302032101000023123330
        220020 310301333010 310200033120132233 012011222331212110003210
        223133 012023331033 311201010010222003 031011131130130301322100
        220233 032133021212 002033313220003011 021001201022122333121210
        221131 123021211021 011020311033013111 131133111310232200010100
        221311 003330120320 003302310210301113 300133013222313013132100
        221301 213221112302 102000223303301302 020202232001231032100000
        220211 030300311230 032111121330123131 301231101310103132203000
    """.split()

    def test_phase_tables(self):
        cases = stored("low_papr.vec")
        for column, length in enumerate((6, 12, 18, 24)):
            r = cases[f"base/m{length}_v0"]["r"]
            for u in range(30):
                phi = [2 * int(digit) - 3 for digit in self.PHI[4 * u + column]]
                np.testing.assert_allclose(r[u], np.exp(0.25j * np.pi * np.array(phi)), atol=1e-6,
                                           err_msg=f"M_ZC = {length}, u = {u}")

    def test_constant_modulus(self):
        for name, case in stored("low_papr.vec").items():
            np.testing.assert_allclose(np.abs(case["r"]), 1, atol=1e-6, err_msg=name)

    def test_hand_values(self):
        """M_ZC = 36: N_ZC = 31, so q = u + 1 for v = 0 and the sequence repeats after 31."""
        r = low_papr.base(4, 0, 36)
        n = np.arange(31)
        np.testing.assert_allclose(r[:31], np.exp(-1j * np.pi * 5 * n * (n + 1) / 31), atol=1e-12)
        np.testing.assert_allclose(r[31:], r[:5], atol=0)
        # M_ZC = 72: N_ZC = 71, u = 0: q-bar = 71/31 = 2.29, q = 2 for v = 0 and 3 for v = 1.
        n = np.arange(71)
        for v, q in ((0, 2), (1, 3)):
            np.testing.assert_allclose(low_papr.base(0, v, 72)[:71],
                                       np.exp(-1j * np.pi * q * n * (n + 1) / 71), atol=1e-12)
        # u = 1: q-bar = 4.58, q = 5 for v = 0 and 4 for v = 1.
        np.testing.assert_allclose(low_papr.base(1, 1, 72)[:71],
                                   np.exp(-1j * np.pi * 4 * n * (n + 1) / 71), atol=1e-12)
        # Table 5.2.2.2-2, u = 0 starts with -3 1.
        np.testing.assert_allclose(low_papr.base(0, 0, 12)[:2], np.sqrt(0.5) * np.array([-1 - 1j, 1 + 1j]),
                                   atol=1e-12)

    def test_cyclic_shifts_are_orthogonal(self):
        r = stored("low_papr.vec")["shifted/m12"]["r"]
        for group in r:
            np.testing.assert_allclose(group @ group.conj().T, 12 * np.eye(12), atol=1e-5)

    def test_second_sequence_only_from_72(self):
        self.assertRaises(ValueError, low_papr.base, 0, 1, 60)


class ZadoffChu(unittest.TestCase):
    # Table 6.3.3.1-7 as printed; Table 6.3.3.1-4 for L_RA = 139 runs 1, 138, 2, 137, ..
    N_CS = [0, 2, 4, 6, 8, 10, 12, 13, 15, 17, 19, 23, 27, 34, 46, 69]
    ROOTS = [root for u in range(1, 70) for root in (u, 139 - u)]

    def test_tables(self):
        tables = stored("zadoff_chu.vec")["tables"]
        self.assertEqual(tables["n_cs"].tolist(), self.N_CS)
        self.assertEqual(tables["root"].tolist(), self.ROOTS)

    def test_frequency_domain_is_the_dft(self):
        for name, case in stored("zadoff_chu.vec").items():
            if name.startswith("shifted/"):
                np.testing.assert_allclose(case["y"], np.fft.fft(case["x"]), atol=2e-5, err_msg=name)

    def test_all_roots(self):
        case = stored("zadoff_chu.vec")["roots"]
        n = np.arange(139)
        for u, y in zip(case["u"].tolist(), case["y"]):
            x = np.fft.ifft(y)
            np.testing.assert_allclose(x, np.exp(-1j * np.pi * u * n * (n + 1) / 139), atol=1e-5)
            np.testing.assert_allclose(np.abs(y), np.sqrt(139), rtol=1e-6)

    def test_preamble_order(self):
        """N_CS = 46 gives three shifts per root and 22 roots; logical index 137 wraps to 0."""
        first = zadoff_chu.preambles(0, 14)
        self.assertEqual(first[:4], [(1, 0), (1, 46), (1, 92), (138, 0)])
        self.assertEqual(len({u for u, _ in first}), 22)
        self.assertEqual([u for u, _ in zadoff_chu.preambles(137, 0)][:3], [70, 1, 138])
        self.assertEqual(zadoff_chu.preambles(137, 15)[:3], [(70, 0), (70, 69), (1, 0)])
        for name, case in stored("zadoff_chu.vec").items():
            if name.startswith("preambles/"):
                n_cs, root = self.N_CS[case["zero_correlation_zone"]], case["root_sequence_index"]
                per_root = 139 // n_cs if n_cs else 1
                self.assertEqual(list(zip(case["u"].tolist(), case["c_v"].tolist())),
                                 [(self.ROOTS[(root + i // per_root) % 138], i % per_root * n_cs)
                                  for i in range(64)], name)


class ReferenceSignals(unittest.TestCase):
    def test_initial_values(self):
        self.assertEqual(reference_signals.shared_channel_init(0, 0, 0, 0), 131072)
        self.assertEqual(reference_signals.shared_channel_init(0, 2, 1, 1), 3 * 3 * 131072 + 3)
        # 280 * 131071 = 36699880; its low 14 bits, 16104, survive the reduction modulo 2^31.
        self.assertEqual(reference_signals.shared_channel_init(19, 13, 65535, 1),
                         16104 * 131072 + 131071)
        # 16 * 2015 = 32240 = 16384 + 15856
        self.assertEqual(reference_signals.control_channel_init(1, 1, 1007), 15856 * 131072 + 2014)
        self.assertEqual(reference_signals.pbch_init(0, 0), 2048 + 64)
        self.assertEqual(reference_signals.pbch_init(7, 1007), 2048 * 8 * 252 + 64 * 8 + 3)
        self.assertEqual(reference_signals.csi_rs_init(0, 4, 0), 5120)
        self.assertEqual(reference_signals.csi_rs_init(1, 8, 1023), 1024 * 23 * 2047 + 1023)

    def test_symbols_follow_the_gold_sequence(self):
        for name, case in stored("reference_signals.vec").items():
            if name.startswith("c_init/"):
                continue
            c = gold.sequence(case["c_init"], 2 * len(case["r"]))
            np.testing.assert_array_equal(case["r"].real < 0, c[0::2] == 1, name)
            np.testing.assert_array_equal(case["r"].imag < 0, c[1::2] == 1, name)
            np.testing.assert_allclose(np.abs(case["r"]), 1, atol=1e-6)


if __name__ == "__main__":
    unittest.main()
