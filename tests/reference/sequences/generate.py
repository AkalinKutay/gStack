#!/usr/bin/env python3
"""Sequence vectors: Gold, PSS/SSS, low-PAPR, Zadoff-Chu, reference signal sequences."""

import pathlib
import sys

import numpy as np

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1]))

from common import driver, stimulus
from common.vecfile import Bits, VectorFile
from sequences import gold, low_papr, reference_signals, sync, zadoff_chu
from sequences.tables_38211 import PRACH_NCS_139, PRACH_ROOT_139


def cf32(values):
    return np.asarray(values).astype(np.complex64)


def build_gold():
    out = VectorFile("Gold sequence c(n), TS 38.211 V17.11.0 5.2.1. c holds c(start) .. "
                     "c(start + length - 1).")
    fixed = [0, 1, 2, 2**30, 2**31 - 1, 0x2AAAAAAA, 0x55555555]
    drawn = [int(v) for v in stimulus.integers("gold/c_init", 25, 2**31)]
    for c_init in fixed + drawn:
        out.add(f"init_{c_init:08x}", c_init=c_init, start=0,
                c=Bits(gold.sequence(c_init, 1024)))
    for bit in range(31):  # one x2 state bit at a time: pins the jump over the first Nc outputs
        out.add(f"unit_{bit}", c_init=1 << bit, start=0, c=Bits(gold.sequence(1 << bit, 256)))
    for c_init, start, length in ((0x12345678, 0, 122112), (0x7FFFFFFF, 131071, 4096),
                                  (0x0ABCDEF1, 63, 1000), (0x0ABCDEF1, 64, 1), (0x0ABCDEF1, 65, 31)):
        out.add(f"offset_{c_init:08x}_{start}_{length}", c_init=c_init, start=start,
                c=Bits(gold.sequence(c_init, length, start)))
    return out


def build_sync():
    out = VectorFile("Synchronization signals, TS 38.211 V17.11.0 7.4.2. pss[N_ID_2][n], "
                     "sss[N_ID_1][N_ID_2][n]; N_ID_cell = 3*N_ID_1 + N_ID_2.")
    out.add("all", pss=np.stack([sync.pss(i) for i in range(3)]),
            sss=np.stack([[sync.sss(i, j) for j in range(3)] for i in range(336)]))
    return out


def build_low_papr():
    out = VectorFile("Low-PAPR sequences of type 1, TS 38.211 V17.11.0 5.2.2. base/*: r[i][n] for "
                     "the groups in u; shifted/m12: r[u][k][n] with alpha = 2*pi*k/12.")
    everything = range(30)
    lengths = [(m, 0, everything) for m in (6, 12, 18, 24, 30, 36, 48, 60)]
    lengths += [(m, v, everything) for m in (72, 96) for v in (0, 1)]
    lengths += [(m, v, (0, 1, 7, 14, 15, 28, 29)) for m in (144, 300, 612, 1272) for v in (0, 1)]
    for m, v, groups in lengths:
        out.add(f"base/m{m}_v{v}", m_zc=m, v=v, u=np.array(groups, dtype=np.uint8),
                r=cf32([low_papr.base(u, v, m) for u in groups]))
    out.add("shifted/m12", m_zc=12, v=0, shift_denominator=12, r=cf32([
        [low_papr.shifted(low_papr.base(u, 0, 12), k, 12) for k in range(12)] for u in everything]))
    return out


def build_zadoff_chu():
    out = VectorFile("PRACH sequences for L_RA = 139, TS 38.211 V17.11.0 6.3.3.1, unrestricted "
                     "sets. y is the unnormalized DFT of x (|y| = sqrt(139)).")
    out.add("tables", root=np.array(PRACH_ROOT_139, dtype=np.uint8),
            n_cs=np.array(PRACH_NCS_139, dtype=np.uint8))
    out.add("roots", u=np.arange(1, 139, dtype=np.uint8),
            y=cf32([zadoff_chu.frequency_domain(u, 0) for u in range(1, 139)]))
    for root, zone in ((0, 14), (1, 0), (37, 8), (100, 14), (130, 14), (137, 0), (137, 15), (64, 1)):
        pairs = zadoff_chu.preambles(root, zone)
        out.add(f"preambles/root{root}_zone{zone}", root_sequence_index=root,
                zero_correlation_zone=zone, u=np.array([u for u, _ in pairs], dtype=np.uint8),
                c_v=np.array([shift for _, shift in pairs], dtype=np.uint8))
    for u, shift in ((1, 0), (1, 46), (138, 92), (70, 1), (129, 138)):
        out.add(f"shifted/u{u}_cv{shift}", u=u, c_v=shift,
                x=cf32(zadoff_chu.time_domain(u, shift)),
                y=cf32(zadoff_chu.frequency_domain(u, shift)))
    return out


def build_reference_signals():
    out = VectorFile("Reference signal sequences r(0) .. r(length-1), TS 38.211 V17.11.0. pdsch "
                     "7.4.1.1.1 (= pusch 6.4.1.1.1.1), pdcch 7.4.1.3.1 (= pucch_f2 6.4.1.3.2.1), "
                     "pbch 7.4.1.4.1, csi_rs 7.4.1.5.2. slot counts within the frame.")

    def add(name, c_init, length, **parameters):
        out.add(name, c_init=c_init, **parameters, r=cf32(reference_signals.sequence(c_init, length)))

    for slot, symbol, n_id, n_scid in ((0, 0, 0, 0), (0, 2, 1, 0), (3, 11, 500, 1), (19, 13, 65535, 1),
                                       (19, 7, 1007, 0), (8, 2, 32768, 1)):
        add(f"pdsch/s{slot}_l{symbol}_id{n_id}_scid{n_scid}",
            reference_signals.shared_channel_init(slot, symbol, n_id, n_scid), 636,
            slot=slot, symbol=symbol, n_id=n_id, n_scid=n_scid)
    for slot, symbol, n_id in ((0, 0, 0), (1, 1, 1007), (19, 13, 65535), (10, 0, 41)):
        c_init = reference_signals.control_channel_init(slot, symbol, n_id)
        for channel, length in (("pdcch", 318), ("pucch_f2", 424)):
            add(f"{channel}/s{slot}_l{symbol}_id{n_id}", c_init, length, slot=slot, symbol=symbol,
                n_id=n_id)
    for ssb_index, n_id in ((0, 0), (0, 1), (0, 500), (3, 1007), (7, 1006)):
        add(f"pbch/ssb{ssb_index}_id{n_id}", reference_signals.pbch_init(ssb_index, n_id), 144,
            ssb_index=ssb_index, n_id=n_id)
    for slot, symbol, n_id in ((0, 4, 0), (1, 8, 1023), (19, 13, 512), (10, 6, 1)):
        add(f"csi_rs/s{slot}_l{symbol}_id{n_id}", reference_signals.csi_rs_init(slot, symbol, n_id),
            318, slot=slot, symbol=symbol, n_id=n_id)

    # c_init over all identities: the products exceed 32 bits before the reduction.
    slots = [(slot, symbol) for slot in (0, 1, 9, 19) for symbol in (0, 2, 7, 11, 13)]
    identities = list(range(0, 65536, 257)) + [65534]
    slot_fields = {"slot": np.array([s for s, _ in slots], dtype=np.uint8),
                   "symbol": np.array([l for _, l in slots], dtype=np.uint8)}
    out.add("c_init/shared_channel", **slot_fields, n_id=np.array(identities, dtype=np.uint16),
            c_init=np.array([[[reference_signals.shared_channel_init(s, l, n, scid)
                               for scid in (0, 1)] for n in identities] for s, l in slots],
                            dtype=np.uint32))
    out.add("c_init/pbch", c_init=np.array([[reference_signals.pbch_init(i, n) for n in range(1008)]
                                            for i in range(8)], dtype=np.uint32))
    out.add("c_init/csi_rs", **slot_fields,
            c_init=np.array([[reference_signals.csi_rs_init(s, l, n) for n in range(1024)]
                             for s, l in slots], dtype=np.uint32))
    return out


if __name__ == "__main__":
    driver.run("sequences", {
        "gold.vec": build_gold,
        "sync.vec": build_sync,
        "low_papr.vec": build_low_papr,
        "zadoff_chu.vec": build_zadoff_chu,
        "reference_signals.vec": build_reference_signals,
    })
