#!/usr/bin/env python3
"""Second implementation of the arithmetic in src/radio/loopback/fading/tdl.cpp.

usage: reference.py [--check tdl_test.cpp]

Prints the values that tdl_test.cpp expects, or checks that the file contains them. The delay
profiles are copied from TS 38.104 V17.23.0 G.2.1.1 once more, and their delay spread is compared
with the one that the standard gives.
"""

import argparse
import importlib.util
import math
import sys
from pathlib import Path

LOOPBACK = Path(__file__).resolve().parent.parent / "loopback" / "reference.py"
spec = importlib.util.spec_from_file_location("loopback_reference", LOOPBACK)
flat = importlib.util.module_from_spec(spec)
spec.loader.exec_module(flat)
MASK64, shift, splitmix = flat.MASK64, flat.shift, flat.splitmix

# Name, r.m.s. delay spread in ns (Table G.2.1.1-1), (delay in ns, power in dB) of the paths
PROFILES = (
    ("TDLA30", 30, ((0, -15.5), (10, 0), (15, -5.1), (20, -5.1), (25, -9.6), (50, -8.2),
                    (65, -13.1), (75, -11.5), (105, -11.0), (135, -16.2), (150, -16.6),
                    (290, -26.2))),
    ("TDLB100", 100, ((0, 0), (10, -2.2), (20, -0.6), (30, -0.6), (35, -0.3), (45, -1.2),
                      (55, -5.9), (120, -2.2), (170, -0.8), (245, -6.3), (330, -7.5),
                      (480, -7.1))),
    ("TDLC300", 300, ((0, -6.9), (65, 0), (70, -7.7), (190, -2.5), (195, -2.4), (200, -9.9),
                      (240, -8.0), (325, -6.6), (520, -7.1), (1045, -13.0), (1510, -14.2),
                      (2595, -16.0))),
)
WAVES, DELAY = 32, 7

GAIN_KEY = 0x0123456789ABCDEF
GAIN_BLOCKS = [-70, *range(-3, 20), 2**38 + 5]  # in this order
RATES = (23_040_000, 46_080_000)
DOPPLER_HZ = (10, 400, 1200)

# The link of the last value; the rest is as in the reference of the channel.
PROFILE, LINK_DOPPLER_HZ = 2, 100


def bessel_i0(x):
    return math.fsum((x / 2) ** (2 * k) / math.factorial(k) ** 2 for k in range(40))


def rounded(x):
    """The math libraries differ in the last digits. No weight may be so close to a tie that this
    could change it."""
    result = round(x)
    if abs(abs(x - result) - 0.5) < 1e-6:
        raise ValueError(f"{x} is too close to a tie")
    return result


class Tdl:
    def __init__(self, paths, rate, doppler_hz, key):
        total = math.fsum(10 ** (db / 10) for _, db in paths)
        self.taps = []  # (delay, weight of every path)
        for tap in range(paths[-1][0] * rate // 10**9 + 16):
            weights = []
            for ns, db in paths:
                away = tap - DELAY - ns * rate / 1e9
                if away <= -8 or away > 8:
                    weights.append(0.0)
                    continue
                window = bessel_i0(4.25 * math.sqrt(1 - (away / 8) ** 2)) / bessel_i0(4.25)
                sinc = math.sin(math.pi * away) / (math.pi * away) if away else 1.0
                weights.append(sinc * window * math.sqrt(10 ** (db / 10) / total))
            if math.fsum(w * w for w in weights) >= 1e-5:
                scale = 2**24 / math.sqrt(WAVES)
                self.taps.append((tap, [rounded(w * scale) for w in weights]))
        doppler = round(doppler_hz / rate * 2**53)
        self.waves = []  # of every path: (phase at 0, advance in 512 samples)
        for p in range(len(paths)):
            offset = 2**56 + (splitmix(key, p) >> 7)
            self.waves.append([(splitmix(key, 12 + 32 * p + n),
                                doppler * self.turn(n * 2**59 + offset)[0]) for n in range(WAVES)])

    @staticmethod
    def turn(phase):
        index, fraction = phase >> 54, (phase >> 38) & 0xFFFF
        return tuple(flat.sine(k) + shift((flat.sine(k + 1) - flat.sine(k)) * fraction, 16)
                     for k in (index + 256, index))

    def point(self, step):
        paths = [[sum(part) for part in zip(*(self.turn((phase + advance * step) & MASK64)
                                              for phase, advance in waves))]
                 for waves in self.waves]
        return [[shift(sum(w * path[part] for w, path in zip(weights, paths)), 24)
                 for part in (0, 1)] for _, weights in self.taps]

    def gains(self, block):
        """Gain of every tap in the block, 4096 is one."""
        step, part = divmod(block, 8)
        return [tuple(max(-32768, min(32767, shift(a * (8 - part) + b * part, 11)))
                      for a, b in zip(*ends))
                for ends in zip(self.point(step), self.point(step + 1))]


def gain_digest(profile, rate, doppler_hz):
    tdl = Tdl(PROFILES[profile][2], rate, doppler_hz, GAIN_KEY)
    samples = [(tap, 0) for tap, _ in tdl.taps]
    for block in GAIN_BLOCKS:
        samples += tdl.gains(block)
    return len(tdl.taps), flat.digest(samples)


def faded(tdl, block):
    """What arrives over the link of the reference of the channel, with the fading added to it."""
    gain = round(10 ** (flat.GAIN_DB / 20) * 2**32)
    step = (4 * round(flat.CFO_HZ / flat.SAMPLE_RATE * 2**62)) & MASK64
    erase_key = splitmix(flat.SEED, (flat.FROM * 64 + flat.TO) * 3)
    threshold = int(flat.ERASE_PROBABILITY * 2**63)
    re, im = (shift(gain * x, 20) for x in flat.turn((step * block) & MASK64))
    sums = [[0, 0] for _ in range(flat.BLOCK)]
    for (delay, _), (c, s) in zip(tdl.taps, tdl.gains(block // 64)):
        a, b = shift(re * c - im * s, 12), shift(re * s + im * c, 12)
        excess = max(0, max(abs(a), abs(b)).bit_length() - 14)
        a, b, down = shift(a, excess), shift(b, excess), 24 - excess
        for k in range(flat.BLOCK):
            at = block + k - flat.DELAY - delay
            if splitmix(erase_key, (at // flat.ERASE_SAMPLES) & MASK64) >> 1 < threshold:
                continue
            i, q = flat.sent(at)
            x, y = (shift(v, 6) for v in flat.turn((step * k) & MASK64))
            u, v = shift(a * x - b * y, 14), shift(a * y + b * x, 14)
            sums[k][0] += shift(i * u - q * v, down)
            sums[k][1] += shift(i * v + q * u, down)
    return sums


def received():
    key = splitmix(flat.SEED, (flat.FROM * 64 + flat.TO) * 3 + 1)
    tdl = Tdl(PROFILES[PROFILE][2], flat.SAMPLE_RATE, LINK_DOPPLER_HZ, key)
    out = []
    for block in range(flat.FIRST // 64 * 64, flat.FIRST + flat.COUNT, 64):
        for k, ((a, b), (c, d)) in enumerate(zip(faded(tdl, block), flat.noise(block))):
            if flat.FIRST <= block + k < flat.FIRST + flat.COUNT:
                out.append(tuple(max(-32768, min(32767, shift(x, 8))) for x in (a + c, b + d)))
    return out


def check_delay_spread():
    for name, expected, paths in PROFILES:
        power = [10 ** (db / 10) for _, db in paths]
        mean = sum(p * ns for p, (ns, _) in zip(power, paths)) / sum(power)
        square = sum(p * (ns - mean) ** 2 for p, (ns, _) in zip(power, paths)) / sum(power)
        if abs(math.sqrt(square) / expected - 1) > 0.005:
            raise ValueError(f"{name}: the delay spread is {math.sqrt(square):.2f} ns")


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--check", type=Path)
    arguments = parser.parse_args()

    check_delay_spread()
    lines = []
    for profile, (name, _, _) in enumerate(PROFILES):
        for rate in RATES:
            taps, value = gain_digest(profile, rate, DOPPLER_HZ[profile])
            lines.append(f"{{TdlProfile::{name.lower()}, {rate}, {DOPPLER_HZ[profile]}, {taps}, "
                         f"0x{value:016X}}},")
    lines.append(f"constexpr uint64_t kFadedDigest = 0x{flat.digest(received()):016X};")
    if arguments.check is None:
        print("\n".join(lines))
        return 0
    text = " ".join(arguments.check.read_text(encoding="utf-8").split())
    missing = [line for line in lines if line not in text]
    for line in missing:
        print(f"{arguments.check}: does not have: {line}")
    return 1 if missing else 0


if __name__ == "__main__":
    sys.exit(main())
