"""AWGN observations of coded bits and the inverse of rate matching, both as log-likelihood ratios.

An LLR is ln(P(bit = 0) / P(bit = 1)): positive means 0.
"""

import numpy as np

from coding import ldpc, ldpc_rate_match, polar
from common import decibel, stimulus

# LLR of a bit that is known to be 0. Finite, so that no inf - inf can occur.
KNOWN_ZERO = 1e5
LLR_SCALE = 64  # llr() yields multiples of 1/64; the vector files hold them as 16-bit integers


def gaussian(label, shape):
    """Standard normal values (Box-Muller) from the hash stream of the label.

    They are rounded to multiples of 2^-12: the last bit of ln, cos and sin depends on the machine.
    """
    count = int(np.prod(shape))
    half = -(-count // 2)
    uniform = (stimulus.integers(label, 2 * half, 1 << 32) + 0.5) / 2.0**32
    radius = np.sqrt(-2.0 * np.log(uniform[:half]))
    angle = 2.0 * np.pi * uniform[half:]
    values = np.concatenate([radius * np.cos(angle), radius * np.sin(angle)])[:count]
    return (np.round(values * 4096) / 4096).reshape(shape)


def llr(bits, snr_db, label, blocks):
    """[len(bits)][blocks]: LLRs of QPSK symbols (one bit per axis) with E_s/N_0 = snr_db.

    y = (1 - 2b) + n with noise variance s = N_0/E_s per axis, LLR = 2y/s, as multiples of 1/64.
    """
    variance = float(decibel.power_ratio(-snr_db))
    received = 1.0 - 2.0 * np.asarray(bits, dtype=np.float64)[:, None]
    received = received + np.sqrt(variance) * gaussian(label, (len(bits), blocks))
    return np.round(2.0 / variance * received * LLR_SCALE) / LLR_SCALE


def to_vector(values):
    """[blocks][n] int16 for a vector file from LLRs [n][blocks]."""
    scaled = values.T * LLR_SCALE
    if np.abs(scaled).max() > 32767 or (scaled != np.round(scaled)).any():
        raise ValueError("LLR does not fit")
    return scaled.astype(np.int16)


def from_vector(field):
    return field.T / LLR_SCALE


def ldpc_buffer(null, graph, z, n_cb, qm, transmissions):
    """Soft circular buffer [n_cb][blocks]; transmissions: (rv, LLRs [E][blocks]) of every one."""
    buffer = 0.0
    for rv, received in transmissions:
        e, blocks = received.shape
        k0 = ldpc_rate_match.start_position(graph, z, n_cb, rv)
        positions = ldpc_rate_match.select_positions(null, n_cb, k0, e)
        order = ldpc_rate_match.interleave(np.arange(e), qm)
        received_in_order = np.empty_like(received)
        received_in_order[order] = received
        combined = np.zeros((n_cb, blocks))
        np.add.at(combined, positions, received_in_order)
        buffer = buffer + combined
    return buffer


def stored_ldpc_start(case):
    """Input of ldpc_bp.decode for a case of ldpc_decode.vec."""
    graph, z = case["base_graph"], case["z"]
    null = np.zeros((ldpc.GRAPHS[graph][2] - 2) * z, dtype=bool)
    null[case["null_begin"]:case["null_end"]] = True
    buffer = ldpc_buffer(null, graph, z, case["n_cb"], case["qm"], [
        (rv, from_vector(case[f"received{i}"])) for i, rv in enumerate(case["rv"].tolist())])
    return ldpc_codeword_llr(buffer, null, graph, z)


def ldpc_codeword_llr(buffer, null, graph, z):
    """[columns*Z][blocks] for the decoder: punctured bits 0, bits outside the buffer 0, fillers."""
    columns = ldpc.GRAPHS[graph][2]
    result = np.zeros((columns * z, buffer.shape[1]))
    result[2 * z:2 * z + len(buffer)] = buffer
    result[2 * z:][null] = KNOWN_ZERO
    return result


def polar_codeword_llr(received, k, length):
    """LLRs of d_0 .. d_(N-1) from the LLRs [E][blocks] of f: clause 5.4.1 undone, I_BIL = 1."""
    e = len(received)
    selected = np.empty_like(received)
    selected[polar.interleave_output(np.arange(e))] = received
    y = np.zeros((length, received.shape[1]))
    if e >= length:
        np.add.at(y, np.arange(e) % length, selected)
    elif 16 * k <= 7 * e:  # puncturing
        y[length - e:] = selected
    else:  # shortening
        y[:e] = selected
        y[e:] = KNOWN_ZERO
    d = np.empty_like(y)
    d[polar.sub_block_index(length)] = y
    return d
