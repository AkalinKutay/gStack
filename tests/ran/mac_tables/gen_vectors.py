#!/usr/bin/env python3
"""Expected values for tables_test.cpp and tbs_test.cpp.

  pdftotext -layout ts_138214v171600p.pdf 38214.txt
  gen_vectors.py 38214.txt > vectors.txt

https://www.etsi.org/deliver/etsi_ts/138200_138299/138214/17.16.00_60/ts_138214v171600p.pdf
The TB sizes come from tests/reference/coding/tbs.py, which reproduces every fixed reference channel
of TS 38.104 Annex A. The MCS and CQI tables are read from the text here once more, not with the
generator of src/ran/mac/tables.

  mcs|<table>|<I_MCS>|<Q_m>|<10 R x 1024>|<hash>
  cqi|<table>|<CQI>|<Q_m>|<10 R x 1024>
  lbrm|<layers>|<Q_m>|<TBS_LBRM for a largest BWP of 1, 2, ... 275 PRBs, equal ones as size*count>

hash: 64-bit FNV-1a over the TB sizes, each as four octets, least significant first, for all
N'_RE of 1 ... 156 and, within each, 1 ... 106 PRBs; one layer.
"""

import itertools
import re
import sys
from fractions import Fraction
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "reference"))

from coding import tbs  # noqa: E402

ORDER = {"QPSK": 2, "16QAM": 4, "64QAM": 6, "256QAM": 8}


def rows(lines, table, size):
    """The columns of the numbered rows below the caption."""
    start = [i for i, line in enumerate(lines) if f"Table {table}:" in line][-1]
    found = []
    for line in lines[start + 1:]:
        fields = line.split()
        if fields and fields[0] == str(len(found)):
            found.append(fields)
            if len(found) == size:
                return found
    sys.exit(f"Table {table}: {len(found)} rows")


def fnv(values):
    digest = 0xCBF29CE484222325
    for value in values:
        for octet in value.to_bytes(4, "little"):
            digest = (digest ^ octet) * 0x100000001B3 % 2**64
    return digest


def main():
    lines = Path(sys.argv[1]).read_text(encoding="utf-8").split("\n")
    for number, table in enumerate(("5.1.3.1-1", "5.1.3.1-2"), 1):
        for index, order, rate, *_ in rows(lines, table, 32):
            if rate == "reserved":
                print(f"mcs|{number}|{index}|{order}|0|0")
                continue
            code_rate = Fraction(rate) / 1024
            digest = fnv(tbs.transport_block_size(re_per_prb * n_prb, code_rate, int(order), 1)
                         for re_per_prb in range(1, 157) for n_prb in range(1, 107))
            print(f"mcs|{number}|{index}|{order}|{10 * Fraction(rate)}|{digest:016x}")
    for number, table in enumerate(("5.2.2.1-2", "5.2.2.1-3"), 1):
        for index, modulation, rate, *_ in rows(lines, table, 16):
            order = ORDER.get(modulation, 0)
            print(f"cqi|{number}|{index}|{order}|{10 * int(rate) if order else 0}")
    for layers in range(1, 5):
        for order in (6, 8):
            sizes = [tbs.tbs_lbrm(n_prb, layers, order) for n_prb in range(1, 276)]
            runs = [f"{size}*{len(list(run))}" for size, run in itertools.groupby(sizes)]
            print(f"lbrm|{layers}|{order}|{' '.join(runs)}")


if __name__ == "__main__":
    main()
