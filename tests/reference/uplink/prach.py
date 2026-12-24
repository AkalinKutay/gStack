"""PRACH with the short preamble formats on 30 kHz, TS 38.211 V17.11.0 clauses 5.3.2 and 6.3.3.

The resource elements have unit amplitude: a_k = y_u,v(k) / sqrt(L_RA). The upconversion of clause
5.4 has no phase restart for the PRACH, so the samples need no phase compensation.
"""

import collections
import math

import numpy as np

from common import exact_trig
from ofdm import waveform
from sequences import zadoff_chu
from uplink.tables_38211 import PRACH_ALLOCATION, PRACH_CONFIGURATIONS_TDD, PRACH_SHORT_FORMATS

SYMBOLS_PER_SLOT = 14

# Sample counts at the sample rate; start counts from the start of the subframe.
Occasion = collections.namedtuple("Occasion", "slot symbol start prefix useful")


def configuration(index):
    """Row of Table 6.3.3.2-3 (FR1, unpaired spectrum)."""
    return dict(PRACH_CONFIGURATIONS_TDD)[index]


def frames(index):
    """(x, y): the PRACH is in the frames with n_f mod x = y."""
    return configuration(index)[1:3]


def occasions(index, sample_rate_hz):
    """PRACH occasions of a frame in time order."""
    name, _, _, subframes, first, slots, count, duration = configuration(index)
    repetitions, prefix_units = dict(PRACH_SHORT_FORMATS)[name]
    size = waveform.fft_size(sample_rate_hz)            # 2048*kappa*2^-mu
    prefix = prefix_units * size // 2048                # the unit is kappa*2^-mu
    if prefix * 2048 != prefix_units * size:
        raise ValueError("cyclic prefix is not a whole number of samples")
    starts = waveform.useful_part_starts(sample_rate_hz)
    result = []
    for subframe in subframes:
        for n_slot in ((1,) if slots == 1 else (0, 1)):
            for n_t in range(count):
                l = first + n_t * duration + SYMBOLS_PER_SLOT * n_slot
                start = starts[l] - waveform.cyclic_prefix(l, sample_rate_hz)
                end, half = start + prefix + repetitions * size, sample_rate_hz // 2000
                n = sum(start <= instant < end for instant in (0, half))
                extension = 16 * n * 2**waveform.MU * size // 2048  # n*16*kappa
                result.append(Occasion(2 * subframe + n_slot, l % SYMBOLS_PER_SLOT, start,
                                       prefix + extension, repetitions * size))
    return result


def allocation():
    """(N_RB^RA, k-bar) for L_RA = 139 with 30 kHz PRACH and PUSCH."""
    return next(row[3:] for row in PRACH_ALLOCATION if row[:3] == (139, 30.0, 30))


def first_subcarrier(carrier_prb, carrier_start, bwp_start, frequency_start, fd_occasion):
    """K*k_1 + k-bar relative to the carrier centre (K = 1, k_0^mu = 0)."""
    blocks, k_bar = allocation()
    return (12 * (bwp_start - carrier_start) - 6 * carrier_prb + 12 * frequency_start
            + 12 * blocks * fd_occasion + k_bar)


def signal(u, cyclic_shift, occasion, subcarrier, sample_rate_hz):
    """s(t) of clause 5.3.2 for the prefix and the useful part of one preamble."""
    size = waveform.fft_size(sample_rate_hz)
    roots = exact_trig.table(size)
    n = np.arange(occasion.prefix + occasion.useful) - occasion.prefix
    a = zadoff_chu.frequency_domain(u, cyclic_shift) / math.sqrt(zadoff_chu.LENGTH)
    total = np.zeros(len(n), dtype=np.complex128)
    for k in range(zadoff_chu.LENGTH):
        total += exact_trig.multiply(a[k], roots[(k + subcarrier) * n % size])
    return total
