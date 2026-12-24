#!/usr/bin/env python3
"""Writes sionna.vec from the reference data that comes with the unit tests of Sionna.

    make_sionna_vectors.py <checkout of https://github.com/NVlabs/sionna>

Used: test/codes/ldpc/k<k>_n<n>_G.npy, the generator matrices of 28 rate-matched codes (positions of
the ones, counted from 1), and test/unit/nr/tb_refs/tb_testcase_<i>.npz, transport blocks with their
coded bits before scrambling. The file format is described in tests/vectors/io/vector_file.h.
"""

import pathlib
import re
import struct
import sys
import zlib

import numpy as np

COMMIT = "e68f1b6bb891e72da4e1d5051030abc21e39364b"
DESCRIPTION = (
    "LDPC reference data of Sionna 2.2.1 (https://github.com/NVlabs/sionna, commit "
    f"{COMMIT}, Apache-2.0). ldpc/*: coded[i] = info[i] * G for random info: the first n bits "
    "behind 2 Z_c that are no filler bits. tb/*: transport block to coded bits before scrambling, "
    "redundancy version 0, no limited buffer; rate_x10240 selects the base graph."
)
WORDS_PER_CODE = 4
MAX_CODE_BLOCKS = 16

TYPE_BIT, TYPE_I64 = 1, 9


def lifting_size(base_graph, k):
    """TS 38.212 V17.13.0 5.2.2."""
    columns = 22 if base_graph == 1 else 10 if k > 640 else 9 if k > 560 else 8 if k > 192 else 6
    sizes = sorted(a << j for a in (2, 3, 5, 7, 9, 11, 13, 15) for j in range(8) if a << j <= 384)
    return next(z for z in sizes if columns * z >= k)


def code_cases(sionna, rng):
    paths = sorted((sionna / "test/codes/ldpc").glob("k*_n*_G.npy"))
    assert len(paths) == 28
    for path in paths:
        k, n = map(int, re.fullmatch(r"k(\d+)_n(\d+)_G", path.stem).groups())
        ones = np.load(path, allow_pickle=False).astype(np.int64) - 1
        base_graph = 2 if k <= 292 or (k <= 3824 and k <= 0.67 * n) or k <= 0.25 * n else 1
        z = lifting_size(base_graph, k)
        info = rng.integers(0, 2, (WORDS_PER_CODE, k), dtype=np.uint8)
        coded = np.zeros((WORDS_PER_CODE, n), dtype=np.uint8)
        for word in range(WORDS_PER_CODE):
            np.bitwise_xor.at(coded[word], ones[1], info[word, ones[0]])
        assert np.array_equal(coded[:, 0], info[:, 2 * z])
        yield f"ldpc/k{k}_n{n}", {"base_graph": base_graph, "z": z, "info": info, "coded": coded}


def tb_cases(sionna):
    for i in range(8):
        data = np.load(sionna / f"test/unit/nr/tb_refs/tb_testcase_{i}.npz", allow_pickle=False)
        tb = data["u_ref"][0].astype(np.uint8)
        if tb.size > 8424 * MAX_CODE_BLOCKS - 24:
            continue  # more code blocks than a cell of 40 MHz has
        yield f"tb/{i}", {
            "rate_x10240": round(float(data["coderate"]) * 10240),
            "qm": int(data["num_bits_per_symbol"]),
            "layers": int(data["num_layers"]),
            "tb": tb,
            "g": data["c_ref_no_scr"][0].astype(np.uint8),
        }


def write(path, cases):
    strings = bytearray()

    def add_string(text):
        offset = len(strings)
        strings.extend(text.encode())
        return offset, len(strings) - offset

    description = add_string(DESCRIPTION)
    case_table, fields = [], []
    for name, values in cases:
        case_table.append(struct.pack("<4I", *add_string(name), len(fields), len(values)))
        for key, value in values.items():
            if isinstance(value, int):
                kind, shape, content = TYPE_I64, (), struct.pack("<q", value)
            else:
                kind, shape, content = TYPE_BIT, value.shape, np.packbits(value, axis=-1).tobytes()
            fields.append((add_string(key), kind, shape, content))

    position = 64 + 16 * len(case_table) + 48 * len(fields) + len(strings)
    field_table, data = bytearray(), bytearray()
    for name, kind, shape, content in fields:
        alignment = 64 if shape else 8
        data.extend(bytes(-(position + len(data)) % alignment))
        dims = tuple(shape) + (1,) * (4 - len(shape))
        field_table.extend(
            struct.pack("<8I2Q", *name, kind, len(shape), *dims, position + len(data), len(content))
        )
        data.extend(content)
    body = b"".join(case_table) + bytes(field_table) + bytes(strings) + bytes(data)
    header = struct.pack(
        "<8s4IQ3I20x",
        b"GSTKVEC",
        1,
        len(case_table),
        len(fields),
        len(strings),
        64 + len(body),
        zlib.crc32(body),
        *description,
    )
    path.write_bytes(header + body)


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    sionna = pathlib.Path(sys.argv[1])
    cases = [*code_cases(sionna, np.random.default_rng(38212)), *tb_cases(sionna)]
    write(pathlib.Path(__file__).with_name("sionna.vec"), cases)


if __name__ == "__main__":
    main()
