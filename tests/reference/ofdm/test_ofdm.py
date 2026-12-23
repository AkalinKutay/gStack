#!/usr/bin/env python3
"""Checks of the symbol level model against NumPy's FFT and hand-computed values."""

import pathlib
import sys
import unittest

import numpy as np

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1]))

from common import driver, vecfile
from ofdm import modulation, waveform


def stored(name):
    return vecfile.read(driver.VECTORS / "ofdm" / name)


class Modulation(unittest.TestCase):
    def test_hand_values(self):
        """Labels with b(0) first, from the formulas of clause 5.1."""
        for bits, norm, point in (
                ([0], 2, 1 + 1j), ([1], 2, -1 - 1j), ([0, 1], 2, 1 - 1j),
                ([0, 0, 0, 0], 10, 1 + 1j), ([1, 0, 1, 0], 10, -3 + 1j), ([0, 1, 0, 1], 10, 1 - 3j),
                ([0, 0, 0, 0, 0, 0], 42, 3 + 3j), ([0, 1, 1, 0, 1, 0], 42, 7 - 3j),
                ([1, 0, 0, 0, 1, 1], 42, -1 + 1j),
                ([0] * 8, 170, 5 + 5j), ([1] * 8, 170, -15 - 15j),
                # I: 8 - (4 + (2 - 1)), Q: -(8 + (4 - (2 + 1)))
                ([0, 1, 0, 1, 1, 0, 0, 1], 170, 3 - 9j)):
            value = modulation.modulate(bits, len(bits))[0] * np.sqrt(norm)
            self.assertAlmostEqual(value, point, places=12, msg=str(bits))

    def test_constellations(self):
        for name, case in stored("modulation.vec").items():
            if not name.endswith("/constellation"):
                continue
            points, qm = case["constellation"].astype(complex), case["qm"]
            self.assertAlmostEqual(np.mean(np.abs(points) ** 2), 1, places=6)
            if qm == 1:
                continue
            distance = np.abs(points[:, None] - points[None, :])
            nearest = distance[distance > 0].min()
            for a, b in zip(*np.nonzero((distance > 0) & (distance < 1.01 * nearest))):
                self.assertEqual(bin(a ^ b).count("1"), 1, name)  # Gray mapping

    def test_symbols_use_the_constellation(self):
        cases = stored("modulation.vec")
        for name, case in cases.items():
            if "bits" in case:
                qm = case["qm"]
                labels = case["bits"].reshape(-1, qm) @ (1 << np.arange(qm)[::-1])
                np.testing.assert_array_equal(cases[f"qm{qm}/constellation"]["constellation"][labels],
                                              case["symbols"], name)


class Dft(unittest.TestCase):
    def test_against_fft(self):
        for name, case in stored("dft.vec").items():
            size = len(case["x"])
            x = case["x"].astype(complex)
            np.testing.assert_allclose(case["forward"], np.fft.fft(x), atol=1e-5, err_msg=name)
            np.testing.assert_allclose(case["inverse"], size * np.fft.ifft(x), atol=1e-5, err_msg=name)


class Waveform(unittest.TestCase):
    FILES = {"ofdm_20mhz.vec": (23040000, 30720000), "ofdm_40mhz.vec": (46080000, 61440000)}

    def test_symbol_lengths(self):
        for rate, size, long, short in ((23040000, 768, 66, 54), (30720000, 1024, 88, 72),
                                        (46080000, 1536, 132, 108), (61440000, 2048, 176, 144)):
            lengths = [waveform.cyclic_prefix(l, rate) for l in range(28)]
            self.assertEqual(lengths, ([long] + [short] * 13) * 2)
            self.assertEqual(waveform.fft_size(rate), size)
            self.assertEqual(sum(lengths) + 28 * size, rate // 1000)

    def test_stored_signal_against_fft(self):
        """Inverse FFT, cyclic prefix and phase of symbol l computed in floating point."""
        for file_name, rates in self.FILES.items():
            cases = stored(file_name)
            self.assertEqual({case["sample_rate_hz"] for case in cases.values()}, set(rates))
            for name, case in cases.items():
                size, rate, grid = case["fft_size"], case["sample_rate_hz"], case["grid"]
                half, position = grid.shape[1] // 2, 0
                for l, row in enumerate(grid):
                    spectrum = np.zeros(size, dtype=complex)
                    spectrum[:half], spectrum[size - half:] = row[half:], row[:half]
                    body = size * np.fft.ifft(spectrum)
                    prefix = int(case["cp"][l])
                    start = position + prefix
                    cycles = case["f0_hz"] * start / rate
                    symbol = np.concatenate([body[size - prefix:], body])
                    symbol = symbol * np.exp(-2j * np.pi * (cycles - np.floor(cycles)))
                    np.testing.assert_allclose(case["samples"][position:start + size], symbol,
                                               atol=5e-4, err_msg=f"{file_name} {name} symbol {l}")
                    position = start + size
                self.assertEqual(position, len(case["samples"]))

    def test_phase_restarts_in_every_symbol(self):
        """Clause 5.4: after a continuous mixer the carrier phase is zero when the prefix ends."""
        for name, case in stored("phase.vec").items():
            self.assertEqual(case["f0_hz"], 3000000000 + 15000 * (case["arfcn"] - 600000))
            for rate in (23040000, 46080000):
                starts = np.array(waveform.useful_part_starts(rate))
                mixer = np.exp(2j * np.pi * ((case["f0_hz"] * starts) % rate) / rate)
                np.testing.assert_allclose(mixer * case["phase"], 1, atol=1e-12, err_msg=name)

    def test_single_elements(self):
        case = stored("ofdm_20mhz.vec")["single_elements"]
        self.assertFalse(case["samples"][-(54 + 768):].any())
        np.testing.assert_array_equal(case["samples"][66 + 768:66 + 768 + 54 + 768], 1)  # carrier


if __name__ == "__main__":
    unittest.main()
