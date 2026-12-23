#!/usr/bin/env python3
"""Coding vectors: CRC, segmentation, LDPC, Polar, small block codes, rate matching."""

import pathlib
import sys

import numpy as np

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1]))

from coding import (crc, ldpc, ldpc_rate_match, polar, segmentation, shared_channel, small_block,
                    tbs)
from coding.frc_38104 import FRC
from coding.tables_38212 import (LIFTING_SIZES, POLAR_INTERLEAVER, POLAR_SEQUENCE,
                                 POLAR_SUB_BLOCK)
from common import driver, stimulus
from common.vecfile import Bits, VectorFile

ALL_Z = sorted(z for sizes in LIFTING_SIZES for z in sizes)


def build_crc():
    out = VectorFile("CRC parity bits, TS 38.212 V17.13.0 5.1. poly: generator without its leading "
                     "term; crc: p_0 is the most significant of its crc_length bits.")
    lengths = (1, 6, 7, 8, 9, 12, 19, 31, 32, 33, 63, 64, 65, 127, 128, 129, 255, 256, 257, 511, 512,
               513, 520, 1023, 1024, 1025, 1536, 1706, 3824, 3848, 8424, 50184, 112648)
    for name, exponents in crc.POLYNOMIALS.items():
        poly = sum(1 << e for e in exponents[1:])
        inputs = [(f"random_{a}", stimulus.bits(f"crc/{name}/{a}", a)) for a in lengths]
        inputs += [("ones_600", np.ones(600, dtype=np.uint8)),
                   ("first_bit_600", np.eye(1, 600, 0, dtype=np.uint8)[0]),
                   ("last_bit_600", np.eye(1, 600, 599, dtype=np.uint8)[0])]
        for label, bits in inputs:
            out.add(f"crc{name.lower()}/{label}", crc_length=crc.length(name), poly=poly,
                    bits=Bits(bits), crc=crc.remainder(bits, name))
    return out


def shortest_block(graph, z):
    """Smallest K' for which clause 5.2.2 picks lifting size z: the largest number of fillers."""
    limit = 8448 if graph == 1 else 3840
    return next(b for b in range(1, limit + 1) if segmentation.plan(b, graph).z == z)


def build_ldpc_encode():
    out = VectorFile("LDPC encoding, TS 38.212 V17.13.0 5.3.2, for every base graph and lifting "
                     "size. info: K' bits before filler insertion; d: N coded bits, the filler "
                     "positions K'-2Z .. K-2Z-1 are written as 0.")
    for graph, columns in ((1, 22), (2, 10)):
        for z in ALL_Z:
            for size in (columns * z, shortest_block(graph, z)):
                name = f"bg{graph}_z{z}_f{columns * z - size}"
                info = stimulus.bits(f"ldpc_encode/{name}", size)
                d, _ = ldpc.encode(graph, z, info)
                out.add(name, base_graph=graph, z=z, i_ls=ldpc.set_index(z),
                        filler=columns * z - size, info=Bits(info), d=Bits(d))
    return out


def build_ldpc_rate_match():
    out = VectorFile("LDPC rate matching of one code block, TS 38.212 V17.13.0 5.4.2. d: N coded "
                     "bits, <NULL> at null_begin .. null_end-1 (stored as 0); f: E bits after "
                     "interleaving; hits: how often each of the first n_cb bits of d was sent.")
    cases = (
        # graph, Z, filler, N_cb (None: N), Q_m, E
        (1, 384, 0, None, 8, 12208),
        (1, 384, 216, 14189, 8, 8608),   # N_cb of TBS_LBRM = 122976 and C = 13
        (1, 352, 40, 16000, 6, 20004),   # wraps inside a limited buffer
        (1, 208, 104, None, 6, 13722),   # almost the whole buffer
        (1, 144, 56, None, 4, 4400),
        (1, 7, 26, None, 4, 1000),       # more than two turns
        (2, 384, 48, None, 2, 14688),
        (2, 384, 0, 9000, 4, 9600),
        (2, 240, 480, None, 2, 6000),
        (2, 60, 120, None, 6, 3600),     # exactly one turn plus the filler gap
        (2, 28, 112, None, 8, 200),      # E ends inside the systematic bits
        (2, 2, 12, None, 2, 72),
    )
    for graph, z, filler, n_cb, qm, e in cases:
        columns = ldpc.GRAPHS[graph][3]
        size = columns * z - filler
        label = f"bg{graph}_z{z}_f{filler}_ncb{n_cb or 'n'}_qm{qm}_e{e}"
        info = stimulus.bits(f"ldpc_rate_match/{label}", size)
        d, null = ldpc.encode(graph, z, info)
        buffer = n_cb or len(d)
        for rv in range(4):
            f, positions = ldpc_rate_match.rate_match(d, null, graph, z, buffer, rv, e, qm)
            out.add(f"{label}/rv{rv}", base_graph=graph, z=z, null_begin=size - 2 * z,
                    null_end=columns * z - 2 * z, n_cb=buffer, qm=qm, rv=rv,
                    k0=ldpc_rate_match.start_position(graph, z, buffer, rv), d=Bits(d), f=Bits(f),
                    hits=np.bincount(positions, minlength=buffer).astype(np.uint8))
    return out


def add_transport_block(out, name, size, rate_x1024, qm, layers, g, lbrm):
    tb, rate = stimulus.bits(f"shared_channel/{name}", size), tbs.code_rate(rate_x1024)
    plan, n_cb, lengths, output = shared_channel.encode(tb, rate, qm, layers, g, range(4), lbrm)
    out.add(name, tb_bits=size, rate_x1024=float(rate_x1024), qm=qm, layers=layers, g_bits=g,
            tbs_lbrm=lbrm or 0, base_graph=plan.base_graph, code_blocks=plan.blocks, z=plan.z,
            k_prime=plan.k_prime, filler=plan.filler, n_cb=n_cb,
            e=np.array(lengths, dtype=np.uint32), tb=Bits(tb),
            **{f"g_rv{rv}": Bits(output[rv]) for rv in range(4)})


def build_shared_channel():
    out = VectorFile("Transport block to concatenated coded bits g, TS 38.212 V17.13.0 6.2.1-6.2.6 "
                     "and 7.2.1-7.2.6. frc/*: TS 38.104 V17.23.0 Annex A channels; tbs_lbrm = 0 "
                     "means I_LBRM = 0. rate_x1024 selects the base graph. allocation/*: size from "
                     "TS 38.214 V17.16.0 5.1.3.2; edge/*: size given.")
    names = ("A1-5", "A3-11", "A3-12", "A3-13", "A3-34", "A3-34A", "A4-11", "A4-12", "A4-13",
             "A4-30", "A4-30A", "A4-32", "A5-11", "A5-12", "A5-13", "A9-3", "A9-4")
    rows = {row["name"]: row for row in FRC}
    for name in names:
        row = rows[f"G-FR1-{name}"]
        add_transport_block(out, f"frc/{name}", row["payload"], row["rate_x1024"], row["qm"],
                            row["layers"], row["bits"], None)

    allocations = (
        # name, PRB, symbols, DM-RS RE per PRB, R*1024, Q_m, layers, (BWP PRB, layers, Q_m) of LBRM
        ("dl_40mhz_256qam", 106, 13, 24, 948, 8, 1, (106, 1, 8)),
        ("dl_40mhz_64qam", 106, 13, 24, 948, 6, 1, (106, 1, 6)),
        ("dl_20mhz_256qam", 51, 13, 24, 948, 8, 1, (51, 1, 8)),
        ("dl_lbrm_4_layers", 51, 13, 24, 772, 6, 1, (51, 4, 6)),
        ("dl_low_rate", 48, 13, 36, 120, 2, 1, (51, 1, 6)),
        ("dl_low_rate_segmented", 106, 13, 36, 193, 2, 1, (106, 1, 6)),
        ("ul_40mhz_256qam", 106, 14, 24, 948, 8, 1, None),
        ("smallest", 1, 4, 12, 120, 2, 1, None),
        # Ends of the K_b ranges of clause 5.2.2 (B = 192, 560, 640) as far as sizes exist
        ("bg2_kb6_largest", 4, 12, 24, 193, 2, 1, None),
        ("bg2_kb8", 4, 12, 12, 308, 2, 1, None),
        ("bg2_kb8_largest", 5, 12, 24, 449, 2, 1, None),
        ("bg2_kb9_smallest", 12, 12, 24, 193, 2, 1, None),
        ("bg2_kb9", 8, 12, 24, 308, 2, 1, None),
        ("bg2_kb9_largest", 10, 12, 24, 251, 2, 1, None),
        ("bg2_two_layers", 8, 12, 24, 449, 2, 2, None),
        # Both sides of A = 292, then A = 3824 with either graph; graph 2 needs no filler bit there
        ("bg2_high_rate_largest", 2, 9, 12, 772, 2, 1, None),
        ("bg1_smallest", 2, 9, 6, 772, 2, 1, None),
        ("bg2_largest_crc16", 27, 12, 24, 602, 2, 1, None),
        ("bg1_largest_crc16", 7, 12, 24, 772, 6, 1, None),
        ("bg1_one_block_largest", 13, 12, 24, 910, 6, 1, None),
        ("bg1_two_blocks_smallest", 14, 12, 24, 873, 6, 1, None),
    )
    for name, prb, symbols, dmrs, rate, qm, layers, limit in allocations:
        n_re = tbs.resource_elements(symbols, dmrs, 0, prb)
        size = tbs.transport_block_size(n_re, tbs.code_rate(rate), qm, layers)
        lbrm = tbs.tbs_lbrm(*limit) if limit else None
        g = (12 * symbols - dmrs) * prb * qm * layers
        add_transport_block(out, f"allocation/{name}", size, rate, qm, layers, g, lbrm)
    # Two blocks of base graph 2 at the largest rate that forces it; TS 38.214 never gives this size
    # at R <= 1/4.
    add_transport_block(out, "edge/bg2_two_blocks_quarter_rate", 3840, 256, 2, 1, 15360, None)
    return out


def add_polar(out, name, payload, check, e, parameters, crc_ones=0):
    a = stimulus.bits(f"polar/{name}", payload)
    parity = crc.parity(np.concatenate([np.ones(crc_ones, dtype=np.uint8), a]), check)
    c, k = np.concatenate([a, parity]), payload + len(parity)
    block = polar.encode(c, e, parameters)
    fields = {"parity_set": np.array(block.parity_set, dtype=np.uint16)} if block.parity_set else {}
    out.add(name, k=k, e=e, n=2**block.n, n_max=parameters.n_max, i_il=parameters.i_il,
            i_bil=parameters.i_bil, n_pc=parameters.n_pc, n_pc_wm=parameters.n_pc_wm,
            crc_length=len(parity), c=Bits(c),
            info_set=np.array(block.info_set, dtype=np.uint16), u=Bits(block.u), d=Bits(block.d),
            f=Bits(block.f), **fields)


def build_polar():
    out = VectorFile("Polar coding and rate matching of one code block, TS 38.212 V17.13.0 5.3.1 "
                     "and 5.4.1. c: K bits, the last crc_length of them the CRC (24C, 11 or 6) of "
                     "the others; for pdcch/* 24 ones precede them in the CRC (7.3.2, RNTI 0). "
                     "info_set: Q_I in increasing index order, parity check positions included; "
                     "u, d: N bits; f: E bits. tables: Q_0..Q_1023 of Table 5.3.1.2-1, Pi_IL_max "
                     "of 5.3.1.1-1, P of 5.4.1.1-1.")
    out.add("tables", sequence=np.array(POLAR_SEQUENCE, dtype=np.uint16),
            input_interleaver=np.array(POLAR_INTERLEAVER, dtype=np.uint8),
            sub_block=np.array(POLAR_SUB_BLOCK, dtype=np.uint8))
    add_polar(out, "pbch", 32, "24C", 864, polar.DOWNLINK)
    for payload in (12, 24, 39, 44, 60, 83, 84, 100, 140):
        for level in (1, 2, 4, 8, 16):
            if payload + 24 <= 108 * level:
                add_polar(out, f"pdcch/a{payload}_al{level}", payload, "24C", 108 * level,
                          polar.DOWNLINK, crc_ones=24)
    lengths = (32, 48, 64, 96, 128, 144, 176, 192, 208, 215, 224, 256, 288, 384, 448, 512, 576, 1024,
               1040, 2048, 8192)
    pairs = [(k, e) for k in (*range(18, 26), 31, 32, 40, 56, 100, 139, 256, 370, 512, 864)
             for e in lengths]
    # N = 1024 with puncturing on both sides of E = 3N/4, at and below K/E = 7/16
    pairs += [(100, 640), (280, 640), (256, 768), (100, 800), (350, 800), (420, 960), (400, 1000)]
    # K/E = 9/16 and E = 9/8*2^m together: N does not step down
    pairs += [(81, 144), (162, 288), (324, 576)]
    for k, e in pairs:
        parameters, check = polar.uci_parameters(k, e), "6" if k <= 25 else "11"
        if k + parameters.n_pc <= e:
            add_polar(out, f"uci/k{k}_e{e}", k - crc.length(check), check, e, parameters)
    return out


def build_uci_polar():
    out = VectorFile("Polar coded UCI part from a_0..a_(A-1) to g_0..g_(E_UCI-1), "
                     "TS 38.212 V17.13.0 6.3.1.2-6.3.1.5: CRC6 or CRC11, up to two code blocks.")
    for size, e_uci in ((12, 32), (12, 64), (12, 256), (19, 128), (20, 64), (20, 512), (22, 128),
                        (63, 256), (359, 1088), (360, 1087), (360, 1088), (361, 1090), (500, 1201),
                        (1012, 1087), (1013, 1500), (1013, 2047), (1706, 8192), (1706, 16384)):
        a = stimulus.bits(f"uci_polar/{size}/{e_uci}", size)
        blocks, _, g = polar.encode_uci(a, e_uci)
        out.add(f"a{size}_e{e_uci}", a_bits=size, e_uci=e_uci, code_blocks=len(blocks), a=Bits(a),
                c=Bits(np.stack(blocks)), g=Bits(g))
    return out


def build_small_block():
    out = VectorFile("Small block codes, TS 38.212 V17.13.0 5.3.3 and 5.4.3. Row w of d is the "
                     "codeword of c_k = bit k of w (c_0 is the least significant bit). In k1/* and "
                     "k2/* the value 2 stands for the placeholder x and 3 for y.")
    for qm in (1, 2, 4, 6, 8):
        out.add(f"k1/qm{qm}", k=1, qm=qm,
                d=np.stack([small_block.encode_one(w, qm) for w in range(2)]))
        out.add(f"k2/qm{qm}", k=2, qm=qm,
                d=np.stack([small_block.encode_two(w & 1, w >> 1, qm) for w in range(4)]))
    for k in range(3, 12):
        words = [small_block.encode([w >> i & 1 for i in range(k)]) for w in range(2**k)]
        out.add(f"k{k}/all", k=k, d=Bits(np.stack(words)))
        for e in (16, 32, 48, 64, 100, 256):
            c = stimulus.bits(f"small_block/{k}/{e}", k)
            out.add(f"k{k}/e{e}", k=k, e=e, c=Bits(c),
                    f=Bits(small_block.rate_match(small_block.encode(c.tolist()), e)))
    return out


if __name__ == "__main__":
    driver.run("coding", {
        "crc.vec": build_crc,
        "ldpc_encode.vec": build_ldpc_encode,
        "ldpc_rate_match.vec": build_ldpc_rate_match,
        "shared_channel.vec": build_shared_channel,
        "polar.vec": build_polar,
        "uci_polar.vec": build_uci_polar,
        "small_block.vec": build_small_block,
    })
