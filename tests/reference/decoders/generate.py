#!/usr/bin/env python3
"""Decoder vectors: received LLRs with the result of the reference decoders; block error rates."""

import pathlib
import sys

import numpy as np

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1]))

from coding import crc, ldpc, ldpc_rate_match, polar
from common import driver, stimulus
from common.vecfile import Bits, VectorFile
from decoders import bler_results, channel, ldpc_bp, polar_sc, simulate

MAX_ITERATIONS = 50


# --- LDPC ------------------------------------------------------------------------------------

# name, base graph, Z, filler bits, N_cb (None: N), Q_m, CRC, ((rv, E, SNR in dB), ..)
LDPC_CASES = (
    ("bg1_z384_high_rate", 1, 384, 0, None, 8, "24B", ((0, 9128, 7.6),)),
    ("bg1_z384_lbrm", 1, 384, 216, 14189, 8, "24B", ((0, 9800, 6.4),)),
    ("bg1_z384_rv0_rv2", 1, 384, 224, None, 6, "24B", ((0, 9000, 1.5), (2, 9000, 1.5))),
    ("bg1_z320", 1, 320, 688, None, 4, "24B", ((0, 9792, 3.4),)),
    ("bg1_z208_all_rows", 1, 208, 200, None, 2, "24A", ((0, 14688, -1.6),)),
    ("bg1_z36_rv3", 1, 36, 40, None, 4, "24A", ((0, 1200, 1.0), (3, 1200, 1.0))),
    ("bg2_z288_all_rows", 2, 288, 72, None, 2, "16", ((0, 14688, -3.8),)),
    ("bg2_z104", 2, 104, 40, None, 4, "16", ((0, 2200, 1.4),)),
    ("bg2_z52_four_transmissions", 2, 52, 12, None, 2, "16",
     ((0, 700, -3.0), (2, 700, -3.0), (3, 700, -3.0), (1, 700, -3.0))),
    ("bg2_z20", 2, 20, 88, None, 2, "16", ((0, 528, -1.5),)),
    ("bg2_z6", 2, 6, 20, None, 2, "16", ((0, 200, 2.0),)),
)


def add_ldpc(out, name, graph, z, filler, n_cb, qm, check, transmissions, blocks):
    size = ldpc.GRAPHS[graph][3] * z - filler
    info = crc.attach(stimulus.bits(f"ldpc_decode/{name}", size - crc.length(check)), check)
    d, null = ldpc.encode(graph, z, info)
    n_cb = n_cb or len(d)
    received = []
    for rv, e, snr_db in transmissions:
        f, _ = ldpc_rate_match.rate_match(d, null, graph, z, n_cb, rv, e, qm)
        received.append((rv, channel.llr(f, snr_db, f"ldpc_decode/{name}/{rv}", blocks)))
    buffer = channel.ldpc_buffer(null, graph, z, n_cb, qm, received)
    start = channel.ldpc_codeword_llr(buffer, null, graph, z)
    table = ldpc_bp.active_rows(graph, z, start)
    result = ldpc_bp.decode(
        table, z, start, MAX_ITERATIONS,
        lambda hard, _: polar_sc.crc_holds(hard.reshape(-1, hard.shape[2])[:size].astype(np.uint8),
                                           check))
    if not result.iterations.all() or (result.bits[:size] != info[:, None]).any():
        raise AssertionError(f"{name}: the reference decoder fails")
    out.add(name, base_graph=graph, z=z, filler=filler, n_cb=n_cb, null_begin=size - 2 * z,
            null_end=size + filler - 2 * z, qm=qm, crc_length=crc.length(check),
            crc_poly=sum(1 << exponent for exponent in crc.POLYNOMIALS[check][1:]),
            rv=np.array([t[0] for t in transmissions], dtype=np.uint8),
            e=np.array([t[1] for t in transmissions], dtype=np.uint32),
            snr_db=np.array([t[2] for t in transmissions]), info=Bits(info),
            active_rows=len(table), iterations=result.iterations.astype(np.uint8),
            **{f"received{i}": channel.to_vector(r) for i, (_, r) in enumerate(received)})


def build_ldpc_decode():
    out = VectorFile(
        "LDPC code blocks after an AWGN channel. info: K' bits, the last crc_length of them the "
        "CRC with generator crc_poly (without its leading term). receivedI[block][i]: LLR of the "
        "I-th transmission as sent, interleaved bits f, in units of 1/64; LLR > 0 means bit 0. "
        "The decoder input is the circular buffer of n_cb bits: undo the interleaver, add all "
        "transmissions; the filler positions null_begin .. null_end-1 are known zeros. snr_db: "
        "E_s/N_0 of QPSK symbols, one bit per axis. iterations: row-serial sum-product iterations "
        "until the CRC holds.")
    for name, *case in LDPC_CASES:
        add_ldpc(out, name, *case, blocks=2 if case[1] >= 200 else 8)
    return out


def build_ldpc_bler():
    out = VectorFile(
        "Block error counts of the row-serial sum-product decoder (double precision, exact check "
        "node rule) on the AWGN channel, rv 0, N_cb = N, one bit per axis of a QPSK symbol with "
        "E_s/N_0 = snr_db. errors[i][n]: of blocks[i] blocks at snr_db[i], those not decoded after "
        "n+1 iterations. Produced by tests/reference/decoders/simulate.py.")
    for name, c in simulate.LDPC.items():
        points = bler_results.POINTS[name]
        out.add(name, base_graph=c.graph, z=c.z, filler=c.filler, e=c.e,
                info_bits=ldpc.GRAPHS[c.graph][3] * c.z - c.filler,
                snr_db=np.array([snr for snr, _, _ in points]),
                blocks=np.array([blocks for _, blocks, _ in points], dtype=np.uint32),
                errors=np.array([blocks - np.cumsum(decoded) for _, blocks, decoded in points])
                .astype(np.uint32))
    return out


# --- Polar -----------------------------------------------------------------------------------

# A, E, SNR in dB
POLAR_CASES = ((12, 64, 2.0), (12, 32, 6.0), (12, 256, -4.0), (19, 128, 0.5), (19, 54, 3.5),
               (20, 64, 4.0), (22, 288, -2.5), (22, 576, -5.0), (40, 160, 2.5), (63, 256, 2.0),
               (100, 512, -0.5), (140, 200, 6.0), (200, 1024, -1.0), (300, 1000, 1.5),
               (500, 700, 6.5), (400, 1088, 4.0))


def build_polar_sc():
    out = VectorFile(
        "Polar coded UCI after an AWGN channel, TS 38.212 V17.13.0 6.3.1.2-6.3.1.4, one code block "
        "or the first of two. c: K bits, CRC included. received[block][i]: LLR of the rate matched "
        "bits f; llr[block][i]: LLR of d_0 .. d_(N-1) after undoing rate matching, 0 for punctured "
        "bits and for the shortened bits marked in known_zero. Both are in units of 1/64. "
        "decoded[block]: K bits of the successive cancellation decoder with the exact check node "
        "rule; ok[block]: they equal c. snr_db: E_s/N_0 of QPSK symbols, one bit per axis.")
    for size, e_uci, snr_db in POLAR_CASES:
        name, blocks = f"a{size}_e{e_uci}", 16 if e_uci <= 300 else 4
        c = polar.uci_segment(stimulus.bits(f"polar_sc/{name}", size), e_uci)
        k, e = len(c[0]), e_uci // len(c)
        parameters = polar.uci_parameters(k, e)
        received = channel.llr(polar.encode(c[0], e, parameters).f, snr_db, f"polar_sc/{name}",
                               blocks)
        result = polar_sc.decode(received, k, parameters)
        good = (result.c == c[0][:, None]).all(axis=0)
        check = "6" if size <= 19 else "11"
        if not np.array_equal(polar_sc.crc_holds(result.c, check), good):
            raise AssertionError(f"{name}: undetected error")
        length = len(result.u)
        llr = channel.polar_codeword_llr(received, k, length)
        known = llr[:, 0] == channel.KNOWN_ZERO
        llr[known] = 0
        out.add(name, a_bits=size, e_uci=e_uci, code_blocks=len(c), k=k, e=e, n=length,
                n_pc=parameters.n_pc, n_pc_wm=parameters.n_pc_wm, crc_length=crc.length(check),
                snr_db=snr_db, c=Bits(c[0]), known_zero=Bits(known),
                received=channel.to_vector(received), llr=channel.to_vector(llr),
                decoded=Bits(result.c.T), ok=good.astype(np.uint8))
    return out


def build_polar_bler():
    out = VectorFile(
        "Block error counts of the successive cancellation decoder (exact check node rule, no "
        "list) for polar coded UCI on the AWGN channel, one bit per axis of a QPSK symbol with "
        "E_s/N_0 = snr_db: errors[i] of blocks[i] blocks at snr_db[i] have a wrong bit among the K "
        "bits. Produced by tests/reference/decoders/simulate.py.")
    for name, c in simulate.POLAR.items():
        points = bler_results.POINTS[name]
        out.add(name, k=c.k, e=c.e, snr_db=np.array([snr for snr, _, _ in points]),
                blocks=np.array([blocks for _, blocks, _ in points], dtype=np.uint32),
                errors=np.array([blocks - sum(decoded) for _, blocks, decoded in points])
                .astype(np.uint32))
    return out


if __name__ == "__main__":
    driver.run("decoders", {
        "ldpc_decode.vec": build_ldpc_decode,
        "ldpc_bler.vec": build_ldpc_bler,
        "polar_sc.vec": build_polar_sc,
        "polar_bler.vec": build_polar_bler,
    })
