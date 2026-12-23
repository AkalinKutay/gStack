"""exp(j*2*pi*p/q) for integers p, q, correctly rounded to double.

libm and SIMD sine routines differ in the last bit between machines and library versions. The
vector files must be byte-identical wherever they are produced, so the angle is reduced exactly and
the series is summed in integer fixed point.
"""

import functools

import numpy as np

BITS = 160


def _pi(bits):
    """floor(pi * 2**bits) with Machin's formula 16*atan(1/5) - 4*atan(1/239)."""
    guard = bits + 32

    def atan_inverse(x):
        term = (1 << guard) // x
        total, divisor, sign = term, 3, -1
        while term:
            term //= x * x
            total += sign * (term // divisor)
            divisor += 2
            sign = -sign
        return total

    return (16 * atan_inverse(5) - 4 * atan_inverse(239)) >> 32


PI = _pi(BITS)


def _cos_sin_octant(numerator, denominator):
    """cos and sin of pi/4 * numerator/denominator for 0 <= numerator <= denominator."""
    x = PI * numerator // (4 * denominator)
    x_squared = x * x >> BITS
    results = []
    for first, k in ((1 << BITS, 1), (x, 2)):
        term, total = first, first
        while term:
            term = (term * x_squared >> BITS) // (k * (k + 1))
            term = -term
            total += term
            k += 2
            if abs(term) <= 1:
                break
        results.append(total)
    return results


@functools.lru_cache(maxsize=None)
def unit(p, q):
    """(cos, sin) of 2*pi*p/q as Python floats."""
    p %= q
    octant, rest = divmod(8 * p, q)
    if octant % 2:  # measure from the nearer axis: the angle left to the next quarter
        cos, sin = _cos_sin_octant(q - rest, q)
        cos, sin = sin, cos
    else:
        cos, sin = _cos_sin_octant(rest, q)
    for _ in range(octant // 2):
        cos, sin = -sin, cos
    scale = 1 << BITS
    return cos / scale, sin / scale  # int / int rounds correctly


def table(q):
    """Complex array w with w[p] = exp(j*2*pi*p/q), p = 0..q-1."""
    values = np.empty(q, dtype=np.complex128)
    for p in range(q):
        values[p] = complex(*unit(p, q))
    return values


def rational(p, q):
    """exp(j*2*pi*p/q) for integer arrays or scalars p with a common denominator q."""
    flat = np.asarray(p, dtype=object).reshape(-1)
    values = np.array([complex(*unit(int(v) % q, q)) for v in flat], dtype=np.complex128)
    return values.reshape(np.shape(p))


def multiply(a, b):
    """Complex product from real operations: some NumPy builds contract it to fused operations."""
    a, b = np.asarray(a), np.asarray(b)
    result = np.empty(np.broadcast(a, b).shape, dtype=np.complex128)
    result.real = a.real * b.real - a.imag * b.imag
    result.imag = a.real * b.imag + a.imag * b.real
    return result
