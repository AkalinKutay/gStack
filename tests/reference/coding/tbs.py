"""Transport block size, TS 38.214 V17.16.0 clauses 5.1.3.2 and 6.1.4.2, in exact arithmetic."""

import math
from fractions import Fraction

from coding.tables_38212 import LBRM_PRB
from coding.tables_38214 import TBS_TABLE


def code_rate(rate_x1024):
    return Fraction(rate_x1024) / 1024


def resource_elements(symbols, dmrs_per_prb, overhead, n_prb):
    """N_RE of step 1."""
    return min(156, 12 * symbols - dmrs_per_prb - overhead) * n_prb


def _floor_log2(value):
    return math.floor(value).bit_length() - 1


def transport_block_size(n_re, rate, qm, layers):
    """Steps 2 to 4."""
    n_info = n_re * rate * qm * layers
    if n_info <= 3824:
        n = max(3, _floor_log2(n_info) - 6)
        quantized = max(24, 2**n * math.floor(n_info / 2**n))
        return next(size for size in TBS_TABLE if size >= quantized)
    n = _floor_log2(n_info - 24) - 5
    quantized = max(3840, 2**n * math.floor((n_info - 24) / 2**n + Fraction(1, 2)))  # ties go up
    if rate <= Fraction(1, 4):
        blocks = math.ceil(Fraction(quantized + 24, 3816))
    elif quantized > 8424:
        blocks = math.ceil(Fraction(quantized + 24, 8424))
    else:
        blocks = 1
    return 8 * blocks * math.ceil(Fraction(quantized + 24, 8 * blocks)) - 24


def tbs_lbrm(largest_bwp_prb, layers, qm):
    """TBS_LBRM, TS 38.212 V17.13.0 clause 5.4.2.1: R = 948/1024, N_RE = 156*n_PRB,LBRM."""
    n_prb = next(value for limit, value in LBRM_PRB if limit is None or largest_bwp_prb <= limit)
    return transport_block_size(156 * n_prb, Fraction(948, 1024), qm, layers)
