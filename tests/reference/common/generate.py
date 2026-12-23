#!/usr/bin/env python3
"""tests/vectors/io/format_sample.vec: one field of every type, checked literally by both readers."""

import pathlib
import sys

import numpy as np

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1]))

from common import driver
from common.vecfile import Bits, VectorFile


def build_format_sample():
    out = VectorFile("Format sample: µ")
    out.add("integers", scalar=-5,
            u8=np.array([0, 1, 255], dtype=np.uint8),
            i8=np.array([-128, 0, 127], dtype=np.int8),
            u16=np.array([[1, 2, 3], [4, 5, 65535]], dtype=np.uint16),
            i16=np.array([-32768, 32767], dtype=np.int16),
            u32=np.array([4294967295], dtype=np.uint32),
            i32=np.array([-2147483648, 2147483647], dtype=np.int32),
            u64=np.array([2**64 - 1, 1], dtype=np.uint64),
            i64=np.array([-(2**63), 2**63 - 1], dtype=np.int64))
    out.add("reals", scalar=0.1,
            f32=np.array([1.5, -0.25], dtype=np.float32),
            f64=np.array([0.1, -1e300]),
            cf32=np.array([[[1 + 2j], [-3 + 0.5j]]], dtype=np.complex64),
            cf64=np.array([0.1 - 0.2j]))
    out.add("bits", one=Bits([1]), nine=Bits([1, 0, 1, 1, 0, 0, 0, 0, 1]),
            rows=Bits([[1, 1, 1], [0, 0, 1]]))
    return out


if __name__ == "__main__":
    driver.run("io", {"format_sample.vec": build_format_sample})
