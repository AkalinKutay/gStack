#!/usr/bin/env python3
"""Symbol level vectors: modulation mapper, DFT, OFDM signal with phase compensation."""

import pathlib
import sys

import numpy as np

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1]))

from common import driver, stimulus
from common.vecfile import Bits, VectorFile
from ofdm import modulation, waveform


def cf32(values):
    return np.asarray(values).astype(np.complex64)


def build_modulation():
    out = VectorFile("Modulation mapper, TS 38.211 V17.11.0 5.1.2-5.1.6. constellation[label]: b(0) "
                     "is the most significant bit of the label; symbols[i] maps bits[qm*i ..].")
    for qm in (1, 2, 4, 6, 8):
        out.add(f"qm{qm}/constellation", qm=qm, constellation=cf32(modulation.constellation(qm)))
        for count in (1, 3, 7, 8, 13, 16, 31, 101, 1272):
            bits = stimulus.bits(f"modulation/{qm}/{count}", qm * count)
            out.add(f"qm{qm}/n{count}", qm=qm, bits=Bits(bits),
                    symbols=cf32(modulation.modulate(bits, qm)))
    return out


def build_dft():
    out = VectorFile("Unnormalized DFT of x: forward[k] = sum x[n]*exp(-j*2*pi*k*n/N), inverse with "
                     "the opposite sign.")
    for size in (512, 768, 1024, 1536, 2048):
        x = stimulus.uniform(f"dft/{size}", size)
        out.add(f"n{size}", x=cf32(x), forward=cf32(waveform.dft(x, -1)),
                inverse=cf32(waveform.dft(x, 1)))
    return out


def arfcn_to_hz(arfcn):
    """TS 38.104 V17.23.0 Table 5.4.2.1-1, 3000 MHz to 24250 MHz."""
    return 3000000000 + 15000 * (arfcn - 600000)


def build_phase():
    out = VectorFile("Phase compensation exp(-j*2*pi*f0*(t_start,l + N_CP,l*Tc)) for the 28 symbols "
                     "of a subframe, TS 38.211 V17.11.0 5.4, 30 kHz. The receiver uses the "
                     "conjugate.")
    for arfcn in (620000, 632628, 636666, 640000, 646668, 653332):
        f0 = arfcn_to_hz(arfcn)
        out.add(f"arfcn{arfcn}", arfcn=arfcn, f0_hz=f0, phase=waveform.phase(f0, 23040000))
    return out


def random_grid(label, symbols, subcarriers):
    """A different modulation in every symbol."""
    rows = []
    for l in range(symbols):
        qm = (2, 4, 6, 8)[l % 4]
        rows.append(modulation.modulate(stimulus.bits(f"{label}/{l}", qm * subcarriers), qm))
    return np.stack(rows)


def add_waveform(out, name, grid, sample_rate_hz, f0_hz):
    grid = cf32(grid)  # the stored float32 grid is the exact input of the sum
    samples = waveform.modulate(grid.astype(np.complex128), sample_rate_hz, f0_hz)
    out.add(name, n_rb=grid.shape[1] // 12, fft_size=waveform.fft_size(sample_rate_hz),
            sample_rate_hz=sample_rate_hz, f0_hz=f0_hz,
            cp=np.array([waveform.cyclic_prefix(l, sample_rate_hz) for l in range(len(grid))],
                        dtype=np.uint16),
            grid=grid, samples=cf32(samples))


def build_ofdm(n_rb, rates_hz, arfcn):
    out = VectorFile("OFDM signal, TS 38.211 V17.11.0 5.3.1, from symbol 0 of a subframe: samples = "
                     "sum_k grid[l][k]*exp(j*2*pi*(k - 6*n_rb)*30 kHz*(t - t_start - T_CP)) * "
                     "phase[l](f0_hz), not scaled. cp: samples per symbol.")
    native, larger = rates_hz
    label = f"ofdm/{n_rb}"
    add_waveform(out, "subframe", random_grid(label, 28, 12 * n_rb), native, arfcn_to_hz(arfcn))
    add_waveform(out, "larger_fft", random_grid(f"{label}/larger", 8, 12 * n_rb), larger,
                 arfcn_to_hz(arfcn))
    # One resource element per symbol and one empty symbol: shows a wrong mapping at a glance.
    single = np.zeros((6, 12 * n_rb), dtype=np.complex128)
    for l, (k, value) in enumerate(((0, 1), (6 * n_rb, 1), (6 * n_rb - 1, 1j), (12 * n_rb - 1, 1),
                                    (6 * n_rb + 1, -1))):
        single[l, k] = value
    add_waveform(out, "single_elements", single, native, 0)
    return out


if __name__ == "__main__":
    driver.run("ofdm", {
        "modulation.vec": build_modulation,
        "dft.vec": build_dft,
        "phase.vec": build_phase,
        "ofdm_20mhz.vec": lambda: build_ofdm(51, (23040000, 30720000), 632628),
        "ofdm_40mhz.vec": lambda: build_ofdm(106, (46080000, 61440000), 640000),
    })
