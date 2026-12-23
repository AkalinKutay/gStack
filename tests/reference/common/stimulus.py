"""Reproducible input data for the vectors.

The streams come from SHAKE-128 of a label. NumPy does not promise the same random stream across
versions; a hash does.
"""

import hashlib

import numpy as np


def _stream(label, size):
    return np.frombuffer(hashlib.shake_128(label.encode("utf-8")).digest(size), dtype=np.uint8)


def bits(label, count):
    return np.unpackbits(_stream(label, (count + 7) // 8), count=count)


def integers(label, count, bound):
    """Integers in [0, bound); the modulo bias of 64-bit words is irrelevant for test data."""
    words = _stream(label, 8 * count).view("<u8")
    return (words % np.uint64(bound)).astype(np.int64)


def uniform(label, shape):
    """Complex values with both parts uniform in [-1, 1) and exactly representable in float32."""
    count = int(np.prod(shape))
    parts = integers(label, 2 * count, 1 << 24) / float(1 << 23) - 1.0
    return (parts[0::2] + 1j * parts[1::2]).reshape(shape)
