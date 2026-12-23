"""Writer and reader of the test vector files (`*.vec`).

One file holds named cases; a case holds named fields; a field is a scalar or an array of up to four
dimensions, last index fastest. Everything is little-endian. The C++ reader is
tests/vectors/io/vector_file.h; both sides are pinned by tests/vectors/io/format_sample.vec.

    offset  size
    0       8     magic "GSTKVEC" and a zero byte
    8       4     format version (1)
    12      4     number of cases
    16      4     number of fields in the whole file
    20      4     size of the string table
    24      8     file size
    32      4     CRC-32 (IEEE 802.3, as zlib) of all bytes from offset 64 to the end
    36      4+4   offset and length of the description inside the string table
    44      20    zero
    64      16*cases   name offset, name length, first field, number of fields (4 x u32)
            48*fields  name offset, name length, type, rank, dims[4] (8 x u32), data offset,
                       data size in bytes (2 x u64); unused dims are 1
            string table (UTF-8, no terminators), then the data

Array data starts on 64-byte boundaries so that it can be handed to vector code directly; scalars
(rank 0) start on 8-byte boundaries. Gaps are zero.

Type Bit is packed with the first bit in the most significant position of the first byte. Every row
(last dimension) starts on a new byte and unused bits of its last byte are zero.
"""

import pathlib
import struct
import zlib

import numpy as np

MAGIC = b"GSTKVEC\0"
VERSION = 1
HEADER_SIZE = 64
CASE = struct.Struct("<4I")
FIELD = struct.Struct("<8I2Q")

BIT = 1
TYPES = {
    2: "<u1", 3: "<i1", 4: "<u2", 5: "<i2", 6: "<u4", 7: "<i4", 8: "<u8", 9: "<i8",
    10: "<f4", 11: "<f8", 12: "<c8", 13: "<c16",
}
CODES = {np.dtype(name): code for code, name in TYPES.items()}


class Bits:
    """Marks an array of 0/1 values that is stored packed."""

    def __init__(self, values):
        self.values = np.asarray(values)
        if self.values.ndim == 0 or not np.isin(self.values, (0, 1)).all():
            raise ValueError("a bit field is an array of zeros and ones")


def _encode(value):
    """(type code, shape, bytes) of a field value."""
    if isinstance(value, Bits):
        return BIT, value.values.shape, np.packbits(value.values.astype(np.uint8), axis=-1).tobytes()
    if isinstance(value, bool):
        value = int(value)
    if isinstance(value, int):
        value = np.array(value, dtype="<i8")
    elif isinstance(value, float):
        value = np.array(value, dtype="<f8")
    if not isinstance(value, (np.ndarray, np.generic)):
        raise TypeError(f"unsupported field value {type(value).__name__}")
    value = np.asarray(value)
    little = value.dtype.newbyteorder("<")
    if little not in CODES or value.ndim > 4 or 0 in value.shape:
        raise TypeError(f"unsupported field {value.dtype} with shape {value.shape}")
    return CODES[little], value.shape, value.astype(little).tobytes()


class VectorFile:
    def __init__(self, description):
        self.description = description
        self.cases = []

    def add(self, name, **fields):
        if name in (case for case, _ in self.cases):
            raise ValueError(f"case '{name}' exists")
        self.cases.append((name, [(key, *_encode(value)) for key, value in fields.items()]))

    def tobytes(self):
        strings, string_offsets = bytearray(), {}

        def intern(text):
            if text not in string_offsets:
                string_offsets[text] = len(strings)
                strings.extend(text.encode("utf-8"))
            return string_offsets[text], len(text.encode("utf-8"))

        description = intern(self.description)
        cases, fields = [], []
        for name, content in self.cases:
            cases.append((*intern(name), len(fields), len(content)))
            fields += [(*intern(key), code, shape, data) for key, code, shape, data in content]

        position = HEADER_SIZE + CASE.size * len(cases) + FIELD.size * len(fields) + len(strings)
        table, chunks, end = bytearray(), [], position
        for offset, length, code, shape, data in fields:
            alignment = 64 if shape else 8
            start = -(-end // alignment) * alignment
            chunks += [bytes(start - end), data]
            end = start + len(data)
            dims = tuple(shape) + (1,) * (4 - len(shape))
            table += FIELD.pack(offset, length, code, len(shape), *dims, start, len(data))

        body = b"".join([*(CASE.pack(*case) for case in cases), bytes(table), bytes(strings), *chunks])
        header = MAGIC + struct.pack("<4IQ3I", VERSION, len(cases), len(fields), len(strings), end,
                                     zlib.crc32(body), *description)
        return header.ljust(HEADER_SIZE, b"\0") + body

    def write(self, path):
        pathlib.Path(path).write_bytes(self.tobytes())


def read(path):
    """{case name: {field name: value}}; bits come back as uint8 arrays, scalars as int or float."""
    raw = pathlib.Path(path).read_bytes()
    version, case_count, field_count, _, size, checksum, _, _ = struct.unpack_from("<4IQ3I", raw, 8)
    if raw[:8] != MAGIC or version != VERSION or size != len(raw):
        raise ValueError(f"{path}: not a version {VERSION} vector file")
    if zlib.crc32(raw[HEADER_SIZE:]) != checksum:
        raise ValueError(f"{path}: checksum mismatch")
    fields_at = HEADER_SIZE + CASE.size * case_count
    strings_at = fields_at + FIELD.size * field_count

    def text(offset, length):
        return raw[strings_at + offset:strings_at + offset + length].decode("utf-8")

    def value(index):
        entry = FIELD.unpack_from(raw, fields_at + FIELD.size * index)
        name, code, rank, dims = text(*entry[:2]), entry[2], entry[3], entry[4:8]
        shape, data = dims[:rank], raw[entry[8]:entry[8] + entry[9]]
        if code == BIT:
            packed = np.frombuffer(data, np.uint8).reshape(*shape[:-1], -1)
            return name, np.unpackbits(packed, axis=-1, count=shape[-1])
        array = np.frombuffer(data, TYPES[code]).reshape(shape)
        return name, array if rank else array.item()

    result = {}
    for index in range(case_count):
        offset, length, first, count = CASE.unpack_from(raw, HEADER_SIZE + CASE.size * index)
        result[text(offset, length)] = dict(value(i) for i in range(first, first + count))
    return result
