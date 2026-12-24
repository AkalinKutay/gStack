#!/usr/bin/env python3
"""Generates the MCS, CQI, TBS and buffer size tables from the published PDFs of TS 38.214 and
TS 38.321.

  generate_tables.py [--specs DIR]           writes the headers
  generate_tables.py [--specs DIR] --check   compares them with the headers in the tree

DIR holds the PDFs under the names they have at ETSI; without --specs they come from there. Their
SHA-256 digests are checked in both cases. Needs pdftotext (poppler-utils), which gives the
position of every word on the page.
"""

import argparse
import hashlib
import html
import re
import subprocess
import sys
import tempfile
import urllib.request
from collections import namedtuple
from pathlib import Path

ETSI = "https://www.etsi.org/deliver/etsi_ts/"
TIMEOUT_S = 120
TABLES = Path(__file__).resolve().parent

Spec = namedtuple("Spec", "title url sha256 header")
PHY_DATA = Spec("TS 38.214 V17.16.0",
                ETSI + "138200_138299/138214/17.16.00_60/ts_138214v171600p.pdf",
                "d9b523b49a65b427f5ca84eab4a29441c45047c9a8dab20bd64067a33bc1346f", "ts38214.h")
MAC = Spec("TS 38.321 V17.15.0",
           ETSI + "138300_138399/138321/17.15.00_60/ts_138321v171500p.pdf",
           "2cfeca73f29d10d5b1082daea3a146fca6b8e6c2acd232ef2c969a03cb1aece4", "ts38321.h")

MODULATION_ORDER = {"QPSK": 2, "16QAM": 4, "64QAM": 6, "256QAM": 8}

Word = namedtuple("Word", "x y text")  # centre of the word


class TableError(Exception):
    pass


def require(condition, message):
    if not condition:
        raise TableError(message)


def read_document(spec, directory):
    if directory:
        data = (directory / spec.url.rpartition("/")[2]).read_bytes()
    else:
        request = urllib.request.Request(spec.url, headers={"User-Agent": "generate-tables/1"})
        with urllib.request.urlopen(request, timeout=TIMEOUT_S) as response:
            data = response.read()
    digest = hashlib.sha256(data).hexdigest()
    require(digest == spec.sha256, f"SHA-256 of {spec.title} is {digest}, expected {spec.sha256}")
    return data


def read_pages(data):
    """The lines of every page, top to bottom, each a list of words from left to right."""
    with tempfile.NamedTemporaryFile(suffix=".pdf") as file:
        file.write(data)
        file.flush()
        text = subprocess.run(["pdftotext", "-bbox", file.name, "-"], check=True,
                              capture_output=True).stdout.decode("utf-8")
    word = re.compile(r'<word xMin="([\d.]+)" yMin="([\d.]+)" xMax="([\d.]+)" yMax="([\d.]+)">'
                      r"(.*?)</word>")
    pages = []
    for page in re.findall(r"<page .*?</page>", text, re.S):
        words = [Word((float(x0) + float(x1)) / 2, (float(y0) + float(y1)) / 2,
                      html.unescape(content)) for x0, y0, x1, y1, content in word.findall(page)]
        lines = []
        for item in sorted(words, key=lambda w: w.y):
            if not lines or item.y - lines[-1][0].y > 1:
                lines.append([])
            lines[-1].append(item)
        pages.append([[w.text for w in sorted(line)] for line in lines])
    return pages


def lines_after(pages, table):
    """The lines behind the caption, over the end of the page; the list of tables is not meant."""
    found = [(p, n) for p, page in enumerate(pages) for n, line in enumerate(page)
             if ("Table", f"{table}:") in zip(line, line[1:])]
    require(len(found) == 1, f"Table {table}: {len(found)} captions")
    page, line = found[0]
    return pages[page][line + 1:] + pages[page + 1]


def collect(table, size, first, entries):
    """The values of the pairs (index, value) by index; ends when all of them are there."""
    values = {}
    for index, value in entries:
        require(first <= index < first + size and index not in values,
                f"Table {table}: index {index}")
        values[index] = value
        if len(values) == size:
            return [values[first + i] for i in range(size)]
    raise TableError(f"Table {table}: {len(values)} of {size} entries")


def modulation_and_rate(pages, table, size):
    """The entries (Q_m, 10 R x 1024) of an MCS or CQI table; rate 0 where it has none."""

    def entries():
        for line in lines_after(pages, table):
            if not line[0].isdecimal():
                continue
            if line[1:] == ["out", "of", "range"]:
                yield int(line[0]), (0, 0)
            elif len(line) == 3 and line[2] == "reserved":
                yield int(line[0]), (int(line[1]), 0)
            elif len(line) == 4 and re.fullmatch(r"\d\.\d+", line[3]):
                order = MODULATION_ORDER.get(line[1]) or int(line[1])
                rate = round(10 * float(line[2]))
                # The table prints the spectral efficiency as well: a check of the other two.
                require(abs(order * rate / 10240 - float(line[3])) < 0.0001,
                        f"Table {table}: efficiency of index {line[0]}")
                yield int(line[0]), (order, rate)

    return collect(table, size, 0, entries())


def block_sizes(pages):
    def entries():
        for line in lines_after(pages, "5.1.3.2-1"):
            if len(line) % 2 == 0 and all(text.isdecimal() for text in line):
                yield from zip(map(int, line[::2]), map(int, line[1::2]))

    sizes = collect("5.1.3.2-1", 93, 1, entries())
    require(sizes == sorted(set(sizes)) and all(size % 8 == 0 for size in sizes),
            "Table 5.1.3.2-1: sizes")
    return sizes


def buffer_sizes(pages, table, size):
    """The upper limits in bytes by index, "UINT32_MAX" where there is none."""

    def entries():
        for line in lines_after(pages, table):
            if not line[0].isdecimal():
                continue
            row = re.findall(r"(\d+) (?:(≤|>) )?(\d+|Reserved)(?= |$)", " ".join(line))
            require(len(row) == 4, f"Table {table}: {line}")
            yield from ((int(index), (relation, value)) for index, relation, value in row)

    levels = collect(table, size, 0, entries())
    if levels[-1] == ("", "Reserved"):
        levels.pop()
    require(levels[0] == ("", "0") and levels[-1] == (">", levels[-2][1])
            and all(relation == "≤" for relation, _ in levels[1:-1]), f"Table {table}: relations")
    limits = [int(value) for _, value in levels[:-1]]
    require(limits == sorted(set(limits)), f"Table {table}: levels")
    return [*limits, "UINT32_MAX"]


def array(comment, declaration, cells):
    lines, line = [], "   "
    for cell in cells:
        if len(line) + len(cell) + 2 > 100:
            lines.append(line)
            line = "   "
        line += f" {cell},"
    return [f"// {comment}", f"inline constexpr {declaration} = {{", *lines, line, "};", ""]


def header(spec, body):
    name = spec.header.removesuffix(".h")
    lines = [
        "#pragma once",
        "",
        f"// {spec.title}, generated by src/ran/mac/tables/generate_tables.py. Do not edit.",
        f"// {spec.url}",
        "",
        "#include <cstdint>",
        "",
        "// clang-format off",
        f"namespace gstack::ran::{name} {{",
        "",
        *body,
        f"}}  // namespace gstack::ran::{name}",
        "// clang-format on",
    ]
    return "\n".join(lines) + "\n"


def phy_data_header(pages):
    body = ["struct Entry {",
            "  uint8_t qam_order;          // Q_m",
            "  uint16_t code_rate_x10240;  // 0: reserved, out of range",
            "};",
            ""]
    for table, size, name, comment in (
            ("5.1.3.1-1", 32, "kMcsTable1", "MCS index table 1, by I_MCS"),
            ("5.1.3.1-2", 32, "kMcsTable2", "MCS index table 2, by I_MCS"),
            ("5.2.2.1-2", 16, "kCqiTable1", "4-bit CQI table, by CQI index"),
            ("5.2.2.1-3", 16, "kCqiTable2", "4-bit CQI table 2, by CQI index")):
        cells = [f"{{{order}, {rate}}}" for order, rate in modulation_and_rate(pages, table, size)]
        body += array(f"Table {table}: {comment}.", f"Entry {name}[{size}]", cells)
    sizes = block_sizes(pages)
    body += array("Table 5.1.3.2-1: TBS in bits for N_info <= 3824.",
                  f"uint16_t kBlockSizes[{len(sizes)}]", map(str, sizes))
    return header(PHY_DATA, body)


def mac_header(pages):
    body = []
    for table, size, bits in (("6.1.3.1-1", 32, 5), ("6.1.3.1-2", 256, 8)):
        limits = buffer_sizes(pages, table, size)
        body += array(f"Table {table}: upper limits in bytes for the {bits}-bit Buffer Size field.",
                      f"uint32_t kBufferSizes{bits}[{len(limits)}]", map(str, limits))
    return header(MAC, body)


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--specs", type=Path, help="directory with the documents")
    parser.add_argument("--check", action="store_true", help="compare only, write nothing")
    arguments = parser.parse_args()
    try:
        headers = {
            TABLES / spec.header: make(read_pages(read_document(spec, arguments.specs)))
            for spec, make in ((PHY_DATA, phy_data_header), (MAC, mac_header))}
    except (TableError, OSError, subprocess.CalledProcessError) as error:
        print(f"generate_tables: {error}", file=sys.stderr)
        return 2
    status = 0
    for path, content in headers.items():
        if not arguments.check:
            path.write_text(content, encoding="utf-8")
        elif not path.is_file() or path.read_text(encoding="utf-8") != content:
            print(f"generate_tables: {path.name} differs", file=sys.stderr)
            status = 1
    return status


if __name__ == "__main__":
    sys.exit(main())
