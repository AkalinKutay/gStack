#!/usr/bin/env python3
"""Second implementation of the arithmetic in src/radio/loopback/channel.h.

usage: reference.py [--check channel_test.cpp]

Prints the values that channel_test.cpp expects, or checks that the file contains them. The channel
promises the same bytes on every machine; this script is what they are compared with. It works on
Python integers and computes every table entry it needs in decimal arithmetic or with the math
module, so it shares neither code nor tables with the C++ implementation.
"""

import argparse
import functools
import math
import sys
from decimal import Decimal
from pathlib import Path

MASK32, MASK64 = 2**32 - 1, 2**64 - 1
BLOCK, LANES = 64, 8

SAMPLE_RATE = 23_040_000
SEED = 20_260_117
FROM, TO = 1, 0
DELAY, GAIN_DB, CFO_HZ, NOISE_DBFS = 37, -6.5, 1234.5, -50.0
ERASE_PROBABILITY, ERASE_SAMPLES = 0.25, 50
FIRST, COUNT = -200, 1000  # received samples


def shift(value, bits):
    return value if bits == 0 else (value + (1 << (bits - 1))) >> bits


def splitmix(seed, index):
    z = (seed + (index + 1) * 0x9E3779B97F4A7C15) & MASK64
    z = ((z ^ (z >> 30)) * 0xBF58476D1CE4E5B9) & MASK64
    z = ((z ^ (z >> 27)) * 0x94D049BB133111EB) & MASK64
    return z ^ (z >> 31)


class Xoshiro:
    def __init__(self, s):
        self.s = list(s)

    def next(self):
        def rotl(x, k):
            return ((x << k) | (x >> (32 - k))) & MASK32

        s = self.s
        result = (rotl((s[0] + s[3]) & MASK32, 7) + s[0]) & MASK32
        t = (s[1] << 9) & MASK32
        s[2] ^= s[0]
        s[3] ^= s[1]
        s[1] ^= s[2]
        s[0] ^= s[3]
        s[2] ^= t
        s[3] = rotl(s[3], 11)
        return result


def x_ln_x(x):
    return x * x.ln() if x else x


@functools.lru_cache(maxsize=None)
def step_radius(exponent, part):
    """Root mean square radius of the numbers v with (2 v + 1) / 2^exponent in
    [1 + part / 256, 1 + (part + 1) / 256); 2^20 is one."""
    begin, end = (-(-(edge << exponent) // 256) // 2 for edge in (256 + part, 257 + part))
    a, b = Decimal(begin) / 2**22, Decimal(end) / 2**22
    square = 2 - 2 * (x_ln_x(b) - x_ln_x(a)) / (b - a)
    return int((square.sqrt() * 2**20).to_integral_value())


def radius(v):
    w = 2 * v + 1
    exponent = w.bit_length() - 1
    return step_radius(exponent, (w * 256 >> exponent) - 256)


def sine(k):
    return round(math.sin(2 * math.pi * k / 1024) * 2**20)


def turn(phase):
    index, fraction = phase >> 54, (phase >> 34) & (2**20 - 1)
    return tuple(
        sine(k) + shift((sine(k + 1) - sine(k)) * fraction, 20) for k in (index + 256, index)
    )


def sent(t):
    """The test signal: a multiplicative scramble of the time, silent before 0."""
    if t < 0:
        return 0, 0
    word = (t * 2654435761 + 12345) & MASK32
    i, q = word >> 16, word & 0xFFFF
    return i - 2**16 * (i >> 15), q - 2**16 * (q >> 15)


def link(block):
    pair = (FROM * 64 + TO) * 3
    erase_key = splitmix(SEED, pair)
    threshold = int(ERASE_PROBABILITY * 2**63)
    gain = round(10 ** (GAIN_DB / 20) * 2**32)
    step = (4 * round(CFO_HZ / SAMPLE_RATE * 2**62)) & MASK64

    re, im = (shift(gain * x, 20) for x in turn((step * block) & MASK64))
    excess = max(0, max(abs(re), abs(im)).bit_length() - 14)
    re, im, down = shift(re, excess), shift(im, excess), 24 - excess
    out = []
    for k in range(BLOCK):
        at = block + k - DELAY
        i, q = sent(at)
        if splitmix(erase_key, (at // ERASE_SAMPLES) & MASK64) >> 1 < threshold:
            i = q = 0
        c, s = (shift(x, 6) for x in turn((step * k) & MASK64))
        a, b = shift(re * c - im * s, 14), shift(re * s + im * c, 14)
        out.append((shift(i * a - q * b, down), shift(i * b + q * a, down)))
    return out


def noise(block):
    key = splitmix(SEED, TO * 65 * 3 + 2)
    sigma = math.sqrt(10 ** (NOISE_DBFS / 10) / 2) * 2**23
    up = 13 - math.floor(math.log2(radius(0) / 2**20 * sigma))
    scale = round(sigma * 2.0 ** (up + 18))
    first = block // BLOCK * 2 * LANES
    lanes = []
    for lane in range(LANES):
        a, b = (splitmix(key, (first + 2 * lane + n) & MASK64) for n in (0, 1))
        lanes.append(Xoshiro((a & MASK32, a >> 32, b & MASK32, b >> 32)))
    out = []
    for k in range(BLOCK):
        word = lanes[k % LANES].next()
        r = shift(radius(word & (2**22 - 1)) * scale, 38)
        angle = 2 * math.pi * ((word >> 22) + 0.5) / 1024
        parts = (round(f(angle) * 2**14) for f in (math.cos, math.sin))
        out.append(tuple(shift(r * x, 14 + up) for x in parts))
    return out


def received():
    out = []
    for block in range(FIRST // BLOCK * BLOCK, FIRST + COUNT, BLOCK):
        for k, ((a, b), (c, d)) in enumerate(zip(link(block), noise(block))):
            if FIRST <= block + k < FIRST + COUNT:
                out.append(tuple(max(-32768, min(32767, shift(x, 8))) for x in (a + c, b + d)))
    return out


def digest(samples):
    """FNV-1a over the little-endian bytes i, q."""
    value = 0xCBF29CE484222325
    for sample in samples:
        for x in sample:
            for byte in (x & 0xFFFF).to_bytes(2, "little"):
                value = ((value ^ byte) * 0x100000001B3) & MASK64
    return value


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--check", type=Path)
    arguments = parser.parse_args()

    samples = received()
    lines = [
        "constexpr uint64_t kSplitMix[] = {" + ", ".join(f"{splitmix(1234567, k)}u" for k in range(3))
        + "};",
        "constexpr cs16 kFirstReceived[] = {"
        + ", ".join(f"{{{i}, {q}}}" for i, q in samples[300:304]) + "};",
        f"constexpr uint64_t kReceivedDigest = 0x{digest(samples):016X};",
    ]
    if arguments.check is None:
        print("\n".join(lines))
        return 0
    text = arguments.check.read_text(encoding="utf-8")
    missing = [line for line in lines if line not in " ".join(text.split())]
    for line in missing:
        print(f"{arguments.check}: does not have: {line}")
    return 1 if missing else 0


if __name__ == "__main__":
    sys.exit(main())
