#!/usr/bin/env python3
"""Checks of the vector file format and of the exact trigonometry."""

import math
import pathlib
import sys
import tempfile
import unittest

import numpy as np

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1]))

from common import decibel, driver, exact_trig, stimulus, vecfile


class VecFile(unittest.TestCase):
    def test_format_sample(self):
        """The literals of generate.py, read back from the stored file."""
        cases = vecfile.read(driver.VECTORS / "io" / "format_sample.vec")
        self.assertEqual(cases["integers"]["scalar"], -5)
        self.assertEqual(cases["integers"]["u16"].tolist(), [[1, 2, 3], [4, 5, 65535]])
        self.assertEqual(cases["integers"]["i64"].tolist(), [-(2**63), 2**63 - 1])
        self.assertEqual(cases["reals"]["scalar"], 0.1)
        self.assertEqual(cases["reals"]["cf32"].tolist(), [[[1 + 2j], [-3 + 0.5j]]])
        self.assertEqual(cases["bits"]["nine"].tolist(), [1, 0, 1, 1, 0, 0, 0, 0, 1])
        self.assertEqual(cases["bits"]["rows"].tolist(), [[1, 1, 1], [0, 0, 1]])

    def test_layout(self):
        out = vecfile.VectorFile("d")
        out.add("a", x=1, y=np.arange(3, dtype=np.int32))
        raw = out.tobytes()
        self.assertEqual(raw[:12], b"GSTKVEC\0\1\0\0\0")
        self.assertEqual(int.from_bytes(raw[24:32], "little"), len(raw))
        self.assertEqual(raw.rindex(np.arange(3, dtype="<i4").tobytes()) % 64, 0)

    def test_rejects(self):
        out = vecfile.VectorFile("d")
        out.add("a", x=1)
        self.assertRaises(ValueError, out.add, "a", x=1)
        self.assertRaises(ValueError, vecfile.Bits, [0, 2])
        self.assertRaises(TypeError, out.add, "b", x=np.zeros(0))
        self.assertRaises(TypeError, out.add, "c", x="text")
        with tempfile.TemporaryDirectory() as directory:
            path = pathlib.Path(directory) / "x.vec"
            damaged = bytearray(out.tobytes())
            damaged[-1] ^= 1
            path.write_bytes(damaged)
            self.assertRaises(ValueError, vecfile.read, path)


class ExactTrig(unittest.TestCase):
    def test_pi(self):
        self.assertEqual(exact_trig.PI * 10**40 >> exact_trig.BITS,
                         31415926535897932384626433832795028841971)  # OEIS A000796

    def test_against_libm(self):
        for q in (1, 2, 3, 5, 8, 62, 139, 278, 1536, 2048, 2422):
            for p in range(-q, q, max(1, q // 97)):
                cos, sin = exact_trig.unit(p, q)
                self.assertAlmostEqual(cos, math.cos(2 * math.pi * p / q), delta=2e-15)
                self.assertAlmostEqual(sin, math.sin(2 * math.pi * p / q), delta=2e-15)

    def test_closed_forms(self):
        self.assertEqual(exact_trig.unit(0, 7), (1.0, 0.0))
        self.assertEqual(exact_trig.unit(1, 4), (0.0, 1.0))
        self.assertEqual(exact_trig.unit(1, 2), (-1.0, 0.0))
        self.assertEqual(exact_trig.unit(3, 4), (0.0, -1.0))
        self.assertEqual(exact_trig.unit(1, 8), (math.sqrt(0.5), math.sqrt(0.5)))
        self.assertEqual(exact_trig.unit(1, 12), (math.sqrt(0.75), 0.5))
        self.assertEqual(exact_trig.unit(1, 6), (0.5, math.sqrt(0.75)))

    def test_multiply(self):
        a, b = stimulus.uniform("a", 50), stimulus.uniform("b", 50)
        np.testing.assert_allclose(exact_trig.multiply(a, b), a * b, atol=1e-15)


class Decibel(unittest.TestCase):
    def test_values(self):
        self.assertEqual(decibel.amplitude(20.0), 10.0)
        self.assertEqual(decibel.amplitude(0.0), 1.0)
        self.assertEqual(decibel.from_power_ratio(100), 20.0)
        for db in (-6.0, -3.0, 0.1, 3.0, 12.5):
            self.assertAlmostEqual(decibel.amplitude(db), 10 ** (db / 20), places=14)
            self.assertAlmostEqual(float(decibel.power_ratio(db)), 10 ** (db / 10), places=13)
            self.assertAlmostEqual(decibel.from_power_ratio(decibel.power_ratio(db)), db, places=14)


if __name__ == "__main__":
    unittest.main()
