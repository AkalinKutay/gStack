#!/usr/bin/env python3
"""Checks of the decoders against exhaustive summation, the code vectors and coding theory."""

import itertools
import math
import pathlib
import sys
import unittest

import numpy as np

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1]))

from coding import ldpc, polar
from common import driver, vecfile
from decoders import bler_results, channel, ldpc_bp, polar_sc, simulate


def stored(directory, name):
    return vecfile.read(driver.VECTORS / directory / name)


def log_sum(values):
    top = max(values)
    return top + math.log(sum(math.exp(v - top) for v in values))


def word_metrics(llr, words):
    """ln P(y | word) up to a constant for every word."""
    return [sum(-l / 2 if bit else l / 2 for bit, l in zip(word, llr)) for word in words]


class Channel(unittest.TestCase):
    def test_noise(self):
        x = channel.gaussian("test/noise", 200000)
        self.assertLess(abs(x.mean()), 4 / math.sqrt(len(x)))
        self.assertLess(abs(x.var() - 1), 4 * math.sqrt(2 / len(x)))
        for limit in (1.0, 2.0, 3.0):
            tail = math.erfc(limit / math.sqrt(2))
            self.assertLess(abs((abs(x) > limit).mean() - tail), 5 * math.sqrt(tail / len(x)))

    def test_llr(self):
        """The LLR of an antipodal signal in Gaussian noise has mean 2/s and variance 4/s."""
        values = channel.llr(np.zeros(1000, dtype=np.uint8), 3.0, "test/llr", 200)
        variance = 10 ** -0.3
        self.assertAlmostEqual(values.mean(), 2 / variance, delta=0.03)
        self.assertAlmostEqual(values.var(), 4 / variance, delta=0.1)
        self.assertLess(channel.llr(np.ones(1000, dtype=np.uint8), 3.0, "test/llr", 1).mean(), 0)


class LdpcBeliefPropagation(unittest.TestCase):
    # Z = 1 and no cycles: every column pair shares at most one row.
    TREE = [[(0, 0), (1, 0), (2, 0)], [(2, 0), (3, 0), (4, 0), (5, 0)], [(5, 0), (6, 0)],
            [(1, 0), (7, 0), (8, 0)]]

    def test_exact_on_a_tree(self):
        """Sum-product computes the true bit marginals if the graph has no cycles."""
        words = [w for w in itertools.product((0, 1), repeat=9)
                 if all(sum(w[c] for c, _ in row) % 2 == 0 for row in self.TREE)]
        self.assertEqual(len(words), 2**5)
        for trial in range(5):
            llr = 1.5 * channel.gaussian(f"test/tree/{trial}", 9)
            metrics = word_metrics(llr, words)
            exact = [log_sum([m for w, m in zip(words, metrics) if not w[i]])
                     - log_sum([m for w, m in zip(words, metrics) if w[i]]) for i in range(9)]
            result = ldpc_bp.decode(self.TREE, 1, llr[:, None], 8,
                                    lambda hard, _: np.zeros(hard.shape[2], dtype=bool))
            np.testing.assert_allclose(result.posterior[:, 0], exact, atol=1e-12)
            self.assertEqual(result.bits[:, 0].tolist(), [int(v < 0) for v in exact])
            self.assertEqual(result.iterations.tolist(), [0])

    def test_check_node(self):
        """tanh rule against the definition: parity of independent bits."""
        incoming = [0.3, -1.7, 4.0, -0.01]
        outgoing = ldpc_bp.check_messages([np.array([v]) for v in incoming])
        for edge in range(4):
            others = [v for i, v in enumerate(incoming) if i != edge]
            weights = [0.0, 0.0]
            for bits in itertools.product((0, 1), repeat=3):
                weights[sum(bits) % 2] += math.prod(
                    1 / (1 + math.exp(v if bit else -v)) for bit, v in zip(bits, others))
            self.assertAlmostEqual(outgoing[edge][0], math.log(weights[0] / weights[1]), places=12)

    def test_rate_matched_vectors(self):
        """All four redundancy versions of every stored code block, noise-free and combined."""
        cases = stored("coding", "ldpc_rate_match.vec")
        for label in sorted({name.rsplit("/", 1)[0] for name in cases}):
            group = [cases[f"{label}/rv{rv}"] for rv in range(4)]
            c = group[0]
            graph, z, d = c["base_graph"], c["z"], c["d"]
            null = np.zeros(len(d), dtype=bool)
            null[c["null_begin"]:c["null_end"]] = True
            buffer = channel.ldpc_buffer(null, graph, z, c["n_cb"], c["qm"], [
                (case["rv"], 4.0 * (1 - 2.0 * case["f"][:, None])) for case in group])
            np.testing.assert_array_equal(
                buffer[:, 0], 4.0 * (1 - 2.0 * d[:c["n_cb"]]) * sum(
                    case["hits"].astype(int) for case in group), label)
            start = channel.ldpc_codeword_llr(buffer, null, graph, z)
            result = ldpc_bp.decode(ldpc_bp.active_rows(graph, z, start), z, start, 30)
            self.assertGreater(result.iterations[0], 0, label)
            self.assertTrue(np.array_equal(result.bits[2 * z:ldpc.GRAPHS[graph][3] * z, 0],
                                           d[:(ldpc.GRAPHS[graph][3] - 2) * z]), label)

    def test_active_rows(self):
        start = np.zeros((68 * 2, 1))
        start[4:2 * 30] = 1.0  # columns 2 .. 29: rows 0 .. 7
        self.assertEqual(len(ldpc_bp.active_rows(1, 2, start)), 8)
        start[2 * 23:] = 0
        self.assertEqual(len(ldpc_bp.active_rows(1, 2, start)), 4)

    def test_stored_blocks_do_not_depend_on_rounding(self):
        """The result must be the same with another libm: disturb the input by 1e-9."""
        for name, c in stored("decoders", "ldpc_decode.vec").items():
            size, z = len(c["info"]), c["z"]
            start = channel.stored_ldpc_start(c)
            start *= 1 + 1e-9 * channel.gaussian(f"test/rounding/{name}", start.shape)
            table = ldpc_bp.active_rows(c["base_graph"], z, start)
            self.assertEqual(len(table), c["active_rows"], name)
            sent = c["info"][:, None].astype(bool)
            result = ldpc_bp.decode(table, z, start, 50, lambda hard, _: (
                hard.reshape(-1, hard.shape[2])[:size] == sent).all(axis=0))
            self.assertEqual(result.iterations.tolist(), c["iterations"].tolist(), name)


class PolarSuccessiveCancellation(unittest.TestCase):
    def test_decisions_by_exhaustive_summation(self):
        """The decision LLR of u_i sums over all later bits, given y and u_0 .. u_(i-1)."""
        matrix = polar.generator(3)
        inputs = np.array(list(itertools.product((0, 1), repeat=8)), dtype=np.uint8)
        words = inputs @ matrix % 2
        for trial in range(4):
            llr = 1.2 * channel.gaussian(f"test/polar/{trial}", 8)
            chosen = {3, 5, 6, 7} if trial % 2 else set(range(8))
            u, decisions = polar_sc.decode_u(llr[:, None], chosen, set())
            metrics = word_metrics(llr, words)
            for i in range(8):
                same = (inputs[:, :i] == u[:i, 0]).all(axis=1)
                split = [log_sum([m for m, keep, row in zip(metrics, same, inputs)
                                  if keep and row[i] == bit]) for bit in (0, 1)]
                self.assertAlmostEqual(decisions[i, 0], split[0] - split[1], places=10)
                self.assertEqual(u[i, 0], int(i in chosen and decisions[i, 0] < 0))

    def test_coding_vectors(self):
        """Noise-free: every stored code block, with input interleaving, parity check bits,
        puncturing, shortening and repetition."""
        cases = {name: c for name, c in stored("coding", "polar.vec").items() if "f" in c}
        self.assertGreater(len(cases), 300)
        for name, c in cases.items():
            parameters = polar.Parameters(
                *(c[field] for field in ("n_max", "i_il", "n_pc", "n_pc_wm", "i_bil")))
            received = 6.0 * (1 - 2.0 * c["f"][:, None])
            if not c["i_bil"]:  # the model undoes the interleaver of the uplink
                received = received[polar.interleave_output(np.arange(c["e"]))]
            result = polar_sc.decode(received, c["k"], parameters)
            self.assertTrue(np.array_equal(result.c[:, 0], c["c"]), name)
            self.assertTrue(np.array_equal(result.u[:, 0], c["u"]), name)

    def test_stored_blocks(self):
        good = 0
        for name, c in stored("decoders", "polar_sc.vec").items():
            self.assertTrue(polar_sc.crc_holds(c["c"][:, None], str(c["crc_length"]))[0], name)
            equal = (c["decoded"] == c["c"]).all(axis=1)
            self.assertEqual(equal.astype(int).tolist(), c["ok"].tolist(), name)
            good += int(equal.sum())
        self.assertGreater(good, 100)


class BlockErrorRate(unittest.TestCase):
    @staticmethod
    def normal_approximation(n, k, snr_db):
        """Best block error rate of any code with n bits on the binary-input AWGN channel, Y.
        Polyanskiy, H. V. Poor, S. Verdu, "Channel coding rate in the finite blocklength regime",
        IEEE Trans. Inf. Theory 56(5), 2010: Q((n*C - k + 0.5*log2(n)) / sqrt(n*V))."""
        variance = 10 ** (-snr_db / 10)
        x = np.linspace(-9, 9, 4001)
        weight = np.exp(-x * x / 2) / math.sqrt(2 * math.pi) * (x[1] - x[0])
        density = 1 - np.log2(1 + np.exp(-(2 / variance + 2 / math.sqrt(variance) * x)))
        capacity = float(weight @ density)
        dispersion = float(weight @ (density - capacity) ** 2)
        return 0.5 * math.erfc((n * capacity - k + 0.5 * math.log2(n))
                               / math.sqrt(2 * n * dispersion))

    def snr_at(self, target, snr_db, rates):
        """Linear interpolation of log10(rate)."""
        for (a, p), (b, q) in zip(zip(snr_db, rates), zip(snr_db[1:], rates[1:])):
            if p >= target >= q and p > q:
                q = max(q, target / 10)
                return a + (b - a) * math.log(p / target) / math.log(p / q)
        self.fail(f"no crossing of {target}: {rates}")

    def limit(self, n, k, target):
        low, high = -12.0, 12.0
        for _ in range(40):
            middle = (low + high) / 2
            low, high = ((middle, high) if self.normal_approximation(n, k, middle) > target
                         else (low, middle))
        return high

    def test_grid_is_complete(self):
        self.assertEqual(set(bler_results.POINTS), {*simulate.LDPC, *simulate.POLAR})
        for name, points in bler_results.POINTS.items():
            grid = (simulate.LDPC.get(name) or simulate.POLAR.get(name)).snr_db
            self.assertEqual(tuple(snr for snr, _, _ in points), grid, name)

    def test_ldpc_against_the_finite_length_limit(self):
        for name, c in stored("decoders", "ldpc_bler.vec").items():
            rates = c["errors"] / c["blocks"][:, None]
            self.assertTrue((np.diff(c["errors"].astype(int), axis=1) <= 0).all(), name)
            limits = (50, 8, 7, 6, 5, 4)  # the scheduler chooses between 8 and 4
            gap = [self.snr_at(0.01, c["snr_db"], rates[:, n - 1])
                   - self.limit(c["e"], c["info_bits"], 0.01) for n in limits]
            print(f"{name}: dB to the limit after", ", ".join(
                f"{n} iterations {value:.2f}" for n, value in zip(limits, gap)))
            self.assertGreater(gap[0], 0, name)
            self.assertLess(gap[0], 1.2, name)
            self.assertEqual(gap, sorted(gap), name)

    def test_polar_against_the_finite_length_limit(self):
        for name, c in stored("decoders", "polar_bler.vec").items():
            rates = c["errors"] / c["blocks"]
            self.assertTrue((np.diff(rates) < 0).all(), name)
            gap = self.snr_at(0.01, c["snr_db"], rates) - self.limit(c["e"], c["k"], 0.01)
            print(f"{name}: {gap:.2f} dB to the limit")
            self.assertGreater(gap, 0, name)
            self.assertLess(gap, 3.5, name)

    def test_repeat_points(self):
        """Counts of another machine may differ in blocks that hardly converge."""
        for name, snr_db, tolerance in (("tbs96_rate_0p21", -3.0, 3), ("a12_e64", 2.0, 0)):
            blocks, decoded = simulate.point(name, snr_db)
            old = {snr: (b, counts) for snr, b, counts in bler_results.POINTS[name]}[snr_db]
            self.assertEqual(blocks, old[0], name)
            self.assertLessEqual(abs(sum(decoded) - sum(old[1])), tolerance, name)


if __name__ == "__main__":
    unittest.main()
