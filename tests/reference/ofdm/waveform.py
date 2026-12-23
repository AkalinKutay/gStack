"""OFDM baseband signal and phase of the upconversion, TS 38.211 V17.11.0 clauses 5.3.1 and 5.4.

30 kHz subcarrier spacing (mu = 1), normal cyclic prefix, one subcarrier spacing on the carrier
(k_0^mu = 0). The sums are evaluated as printed; no FFT is involved.
"""

from fractions import Fraction

import numpy as np

from common import exact_trig

MU = 1
SUBCARRIER_SPACING_HZ = 15000 * 2**MU
SYMBOLS_PER_SUBFRAME = 14 * 2**MU
TC = Fraction(1, 480000 * 4096)
KAPPA = 64


def _in_samples(duration_tc, sample_rate_hz):
    samples = duration_tc * TC * sample_rate_hz
    if samples.denominator != 1:
        raise ValueError(f"{duration_tc} Tc is not a whole number of samples")
    return int(samples)


def cyclic_prefix(symbol, sample_rate_hz):
    """N_CP,l in samples; symbol counts from the start of the subframe."""
    extra = 16 * KAPPA if symbol in (0, 7 * 2**MU) else 0
    return _in_samples(Fraction(144 * KAPPA, 2**MU) + extra, sample_rate_hz)


def fft_size(sample_rate_hz):
    return _in_samples(Fraction(2048 * KAPPA, 2**MU), sample_rate_hz)


def useful_part_starts(sample_rate_hz):
    """Sample index of t_start,l + N_CP,l for every symbol of a subframe."""
    starts, position = [], 0
    for symbol in range(SYMBOLS_PER_SUBFRAME):
        position += cyclic_prefix(symbol, sample_rate_hz)
        starts.append(position)
        position += fft_size(sample_rate_hz)
    return starts


def phase(f0_hz, sample_rate_hz):
    """exp(-j*2*pi*f0*(t_start,l + N_CP,l*Tc)) for a transmitter whose carrier runs continuously.

    Clause 5.4 restarts the carrier phase at t_start,l + N_CP,l in every symbol.
    """
    starts = np.array(useful_part_starts(sample_rate_hz), dtype=object)
    return exact_trig.rational(-f0_hz * starts, sample_rate_hz)


def dft(x, sign):
    """sum_n x[n]*exp(sign*j*2*pi*k*n/N) without normalization."""
    size = len(x)
    roots, k = exact_trig.table(size), np.arange(size)
    total = np.zeros(size, dtype=np.complex128)
    for n in range(size):
        total += exact_trig.multiply(x[n], roots[sign * k * n % size])
    return total


def modulate(grid, sample_rate_hz, f0_hz):
    """Samples of the symbols in grid[l][k], starting with symbol 0 of a subframe.

    s_l(t) of clause 5.3.1 at t = n/fs times phase(f0_hz); amplitudes are not scaled.
    """
    symbols, subcarriers = grid.shape
    size = fft_size(sample_rate_hz)
    roots, factors = exact_trig.table(size), phase(f0_hz, sample_rate_hz)
    output = []
    for symbol in range(symbols):
        prefix = cyclic_prefix(symbol, sample_rate_hz)
        n = np.arange(size + prefix) - prefix
        total = np.zeros(size + prefix, dtype=np.complex128)
        for k in np.flatnonzero(grid[symbol]):
            total += exact_trig.multiply(grid[symbol, k],
                                         roots[(int(k) - subcarriers // 2) * n % size])
        output.append(exact_trig.multiply(total, factors[symbol]))
    return np.concatenate(output)
