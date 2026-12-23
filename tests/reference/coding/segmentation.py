"""Transport block CRC, base graph choice and segmentation for LDPC.

TS 38.212 V17.13.0 clauses 6.2.1-6.2.3 (equal to 7.2.1-7.2.3) and 5.2.2.
"""

import collections
import math
from fractions import Fraction

import numpy as np

from coding import crc
from coding.tables_38212 import LIFTING_SIZES

Plan = collections.namedtuple("Plan", "base_graph blocks k_prime k z filler")


def transport_block_crc(size):
    return "24A" if size > 3824 else "16"


def base_graph(size, rate):
    """rate is a Fraction; 0.67 and 0.25 are the decimal limits of clause 7.2.2."""
    if size <= 292 or (size <= 3824 and rate <= Fraction(67, 100)) or rate <= Fraction(1, 4):
        return 2
    return 1


def plan(b, graph):
    """Clause 5.2.2 for B = b bits (transport block with its CRC)."""
    k_cb = 8448 if graph == 1 else 3840
    if b <= k_cb:
        blocks, b_prime = 1, b
    else:
        blocks = math.ceil(Fraction(b, k_cb - 24))
        b_prime = b + 24 * blocks
    if b_prime % blocks:
        raise ValueError(f"B' = {b_prime} is not divisible by C = {blocks}")
    k_prime = b_prime // blocks
    if graph == 1:
        k_b = 22
    elif b > 640:
        k_b = 10
    elif b > 560:
        k_b = 9
    elif b > 192:
        k_b = 8
    else:
        k_b = 6
    z = min(size for sizes in LIFTING_SIZES for size in sizes if k_b * size >= k_prime)
    k = (22 if graph == 1 else 10) * z
    return Plan(graph, blocks, k_prime, k, z, k - k_prime)


def segment(bits, graph):
    """Code blocks c_r without filler bits: C rows of K' bits, CRC24B included if C > 1."""
    layout = plan(len(bits), graph)
    if layout.blocks == 1:
        return layout, np.asarray(bits, dtype=np.uint8).reshape(1, -1)
    parts = np.asarray(bits, dtype=np.uint8).reshape(layout.blocks, layout.k_prime - 24)
    return layout, np.stack([crc.attach(part, "24B") for part in parts])
