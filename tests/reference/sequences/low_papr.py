"""Low-PAPR sequences of type 1, TS 38.211 V17.11.0 clause 5.2.2."""

from fractions import Fraction
import math

import numpy as np

from common import exact_trig
from sequences.tables_38211 import LOW_PAPR_PHI


def _largest_prime_below(limit):
    return next(n for n in range(limit - 1, 1, -1)
                if all(n % d for d in range(2, math.isqrt(n) + 1)))


def base(u, v, length):
    """Base sequence of group u, number v."""
    if v not in ((0, 1) if length >= 72 else (0,)) or not 0 <= u < 30:
        raise ValueError(f"no base sequence u = {u}, v = {v}, M_ZC = {length}")
    n = np.arange(length)
    if length in LOW_PAPR_PHI:
        return exact_trig.rational(np.array(LOW_PAPR_PHI[length][u]), 8)
    if length == 30:
        return exact_trig.rational(-(u + 1) * (n + 1) * (n + 2), 62)
    if length < 36:
        raise ValueError(f"M_ZC = {length}")
    n_zc = _largest_prime_below(length)
    q_bar = Fraction(n_zc * (u + 1), 31)
    q = math.floor(q_bar + Fraction(1, 2)) + v * (-1) ** math.floor(2 * q_bar)
    m = n % n_zc
    return exact_trig.rational(-q * m * (m + 1), 2 * n_zc)


def shifted(sequence, numerator, denominator):
    """exp(j*alpha*n) * r(n) with alpha = 2*pi*numerator/denominator."""
    n = np.arange(len(sequence))
    return exact_trig.multiply(exact_trig.rational(numerator * n, denominator), sequence)
