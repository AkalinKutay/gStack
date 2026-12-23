"""Length-31 Gold sequence, TS 38.211 V17.11.0 clause 5.2.1."""

import functools

import numpy as np

NC = 1600


@functools.lru_cache(maxsize=None)
def _x1(length):
    x = [1] + [0] * 30
    for n in range(length - 31):
        x.append((x[n + 3] + x[n]) % 2)
    return np.array(x[:length], dtype=np.uint8)


def sequence(c_init, length, start=0):
    """c(start) .. c(start + length - 1)."""
    if not 0 <= c_init < 2**31:
        raise ValueError(f"c_init = {c_init}")
    total = NC + start + length
    x2 = [c_init >> i & 1 for i in range(31)]
    for n in range(total - 31):
        x2.append((x2[n + 3] + x2[n + 2] + x2[n + 1] + x2[n]) % 2)
    x1 = _x1(-(-total // 4096) * 4096)[:total]
    return (x1 ^ np.array(x2, dtype=np.uint8))[NC + start:]
