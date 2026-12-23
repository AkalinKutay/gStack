#!/usr/bin/env python3
"""Generates the LDPC and Polar tables from the published PDF of TS 38.212.

  generate_tables.py [--pdf FILE]           writes the headers
  generate_tables.py [--pdf FILE] --check   compares them with the headers in the tree

Without --pdf the document comes from ETSI. Its SHA-256 digest is checked in both cases. Needs
pdftotext (poppler-utils), which gives the position of every word on the page.
"""

import argparse
import hashlib
import html
import re
import subprocess
import sys
import tempfile
import urllib.request
from collections import Counter, namedtuple
from pathlib import Path

VERSION = "V17.13.0"
URL = ("https://www.etsi.org/deliver/etsi_ts/138200_138299/138212/17.13.00_60/"
       "ts_138212v171300p.pdf")
SHA256 = "9d1239af3725dccaefd6788a212420f3e4d10648060cc0ef2ed933b6706dad71"
TIMEOUT_S = 120

PHY = Path(__file__).resolve().parents[2]
LDPC_HEADER = PHY / "ldpc/tables/ts38212_ldpc.h"
POLAR_HEADER = PHY / "polar/tables/ts38212_polar.h"

Word = namedtuple("Word", "x y text")  # centre of the word


class TableError(Exception):
    pass


def require(condition, message):
    if not condition:
        raise TableError(message)


def read_document(path):
    if path:
        data = path.read_bytes()
    else:
        request = urllib.request.Request(URL, headers={"User-Agent": "generate-tables/1"})
        with urllib.request.urlopen(request, timeout=TIMEOUT_S) as response:
            data = response.read()
    digest = hashlib.sha256(data).hexdigest()
    require(digest == SHA256, f"SHA-256 of the document is {digest}, expected {SHA256}")
    return data


def read_pages(data):
    """The words of every page."""
    with tempfile.NamedTemporaryFile(suffix=".pdf") as file:
        file.write(data)
        file.flush()
        text = subprocess.run(["pdftotext", "-bbox", file.name, "-"], check=True,
                              capture_output=True).stdout.decode("utf-8")
    word = re.compile(r'<word xMin="([\d.]+)" yMin="([\d.]+)" xMax="([\d.]+)" yMax="([\d.]+)">'
                      r"(.*?)</word>")
    return [[Word((float(x0) + float(x1)) / 2, (float(y0) + float(y1)) / 2, html.unescape(text))
             for x0, y0, x1, y1, text in word.findall(page)]
            for page in re.findall(r"<page .*?</page>", text, re.S)]


def lines_of(page):
    """The words of a page as lines, top to bottom, each from left to right."""
    lines = []
    for word in sorted(page, key=lambda w: w.y):
        if not lines or word.y - lines[-1][0].y > 1:
            lines.append([])
        lines[-1].append(word)
    return [sorted(line) for line in lines]


def numbers(line):
    """The values of a line of integers, None for any other line."""
    return [int(w.text) for w in line] if all(w.text.isdecimal() for w in line) else None


def find_caption(pages, table):
    """Page and line of the caption; the list of tables is not part of the document."""
    found = [(p, n) for p, page in enumerate(pages) for n, line in enumerate(lines_of(page))
             if any(a.text == "Table" and b.text == f"{table}:" for a, b in zip(line, line[1:]))]
    require(len(found) == 1, f"Table {table}: {len(found)} captions")
    return found[0]


def pair_table(pages, table, size):
    """A table of (index, value) pairs, several of them side by side, for the indices below size."""
    first, caption = find_caption(pages, table)
    values = {}
    for p in range(first, len(pages)):
        for line in lines_of(pages[p])[caption + 1 if p == first else 0:]:
            row = numbers(line)
            if not row or len(row) % 2:
                continue
            for index, value in zip(row[::2], row[1::2]):
                require(index < size and index not in values, f"Table {table}: index {index}")
                values[index] = value
            if len(values) == size:
                return [values[i] for i in range(size)]
    raise TableError(f"Table {table}: {len(values)} of {size} entries")


def lifting_sets(pages):
    """Table 5.3.2-1: the lifting sizes of every set index."""
    page, caption = find_caption(pages, "5.3.2-1")
    sets = []
    for line in lines_of(pages[page])[caption + 1:]:
        match = re.fullmatch(r"(\d) \{([\d, ]+)\}", " ".join(w.text for w in line))
        if match:
            require(int(match[1]) == len(sets), "Table 5.3.2-1: set index out of order")
            sets.append([int(z) for z in match[2].split(",")])
    require(len(sets) == 8, f"Table 5.3.2-1: {len(sets)} sets")
    return sets


def base_graph(pages, table, rows, edges):
    """Tables 5.3.2-2 and -3 as [row i, column j, V_ij for set 0, ..., set 7].

    The table fills the two pages behind its caption, in two halves side by side: first the left
    halves of both pages, then the right ones.
    """
    first = find_caption(pages, table)[0] + 1
    halves = [[], []]
    for page in pages[first:first + 2]:
        words = [w for w in page if w.text.isdecimal()]
        count = Counter(round(w.x) for w in words)
        columns = sorted(x for x, n in count.items() if n > max(count.values()) / 2)
        require(len(columns) == 18, f"Table {table}: {len(columns)} columns on a page")
        for half, left in ((0, 0.0), (1, columns[8])):
            cells = columns[9 * half:9 * half + 9]
            entries = []  # (y, [j, V_ij...])
            for line in lines_of(words):
                row = {round(w.x): int(w.text) for w in line if round(w.x) in cells}
                if len(row) == 9:
                    entries.append((line[0].y, [row[x] for x in cells]))
            top, bottom = entries[0][0] - 1, entries[-1][0] + 1
            labels = [w for w in words if left + 9 < w.x < cells[0] - 9 and top < w.y < bottom]
            halves[half].append((entries, sorted(labels, key=lambda w: w.y)))

    result = []
    row = -1
    previous = 0
    for entries, labels in halves[0] + halves[1]:
        spans = {}  # row -> its first and last y in this half
        continued = row
        for y, (column, *shifts) in entries:
            if column <= previous:  # j rises within a row
                row += 1
            previous = column
            result.append([row, column, *shifts])
            spans[row] = (spans.get(row, (y,))[0], y)
        # The row index stands in the middle of its cell: an independent check of the row limits.
        # Where a cell continues on the next page, the index may be missing.
        if len(labels) < len(spans) and continued in spans:
            del spans[continued]
        require([int(w.text) for w in labels] == list(spans), f"Table {table}: row indices")
        for label, (top, bottom) in zip(labels, spans.values()):
            require(abs(label.y - (top + bottom) / 2) < 1, f"Table {table}: row {label.text}")
    require(row + 1 == rows and len(result) == edges,
            f"Table {table}: {row + 1} rows, {len(result)} entries")
    return result


def braces(values):
    return "{" + ", ".join(map(str, values)) + "}"


def flat_array(values, width=16):
    rows = [values[i:i + width] for i in range(0, len(values), width)]
    return ["    " + ", ".join(map(str, row)) + "," for row in rows]


def header(namespace_body):
    lines = [
        "#pragma once",
        "",
        f"// TS 38.212 {VERSION}, generated by "
        "src/phy/ldpc/tables/generate_tables.py. Do not edit.",
        f"// {URL}",
        "",
        "#include <cstdint>",
        "",
        "// clang-format off",
        "namespace gstack::phy::ts38212 {",
        "",
        *namespace_body,
        "}  // namespace gstack::phy::ts38212",
        "// clang-format on",
    ]
    return "\n".join(lines) + "\n"


def ldpc_header(pages):
    sets = lifting_sets(pages)
    graph1 = base_graph(pages, "5.3.2-2", 46, 316)
    graph2 = base_graph(pages, "5.3.2-3", 42, 197)
    body = ["// Table 5.3.2-1: lifting sizes Z of the sets i_LS = 0, ..., 7, filled up with 0.",
            "inline constexpr uint16_t kLiftingSets[8][8] = {"]
    body += [f"    {braces(sizes + [0] * (8 - len(sizes)))}," for sizes in sets]
    body += ["};", ""]
    for number, table, graph in ((1, "5.3.2-2", graph1), (2, "5.3.2-3", graph2)):
        body += [f"// Table {table}: row i, column j, V_ij for i_LS = 0, ..., 7.",
                 f"inline constexpr uint16_t kBaseGraph{number}[{len(graph)}][10] = {{"]
        body += [f"    {braces(entry)}," for entry in graph]
        body += ["};", ""]
    return header(body)


def polar_header(pages):
    sequence = pair_table(pages, "5.3.1.2-1", 1024)
    interleaver = pair_table(pages, "5.3.1.1-1", 164)
    sub_block = pair_table(pages, "5.4.1.1-1", 32)
    for values in (sequence, interleaver, sub_block):
        require(sorted(values) == list(range(len(values))), "a Polar table is no permutation")
    return header([
        "// Table 5.3.1.2-1: bit indices Q_0, ..., Q_1023 in ascending order of reliability. The",
        "// sequence for N < 1024 is the subsequence of the values below N (5.3.1.2).",
        "inline constexpr uint16_t kPolarSequence[1024] = {", *flat_array(sequence), "};", "",
        "// Table 5.3.1.1-1: interleaving pattern Pi_IL_max(m) for K_IL_max = 164.",
        "inline constexpr uint8_t kPolarInputInterleaver[164] = {", *flat_array(interleaver), "};",
        "",
        "// Table 5.4.1.1-1: sub-block interleaver pattern P(i).",
        "inline constexpr uint8_t kPolarSubBlockInterleaver[32] = {", *flat_array(sub_block), "};",
        "",
    ])


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--pdf", type=Path, help="the document, if it is already on the disk")
    parser.add_argument("--check", action="store_true", help="compare only, write nothing")
    arguments = parser.parse_args()
    try:
        pages = read_pages(read_document(arguments.pdf))
        headers = {LDPC_HEADER: ldpc_header(pages), POLAR_HEADER: polar_header(pages)}
    except (TableError, OSError, subprocess.CalledProcessError) as error:
        print(f"generate_tables: {error}", file=sys.stderr)
        return 2
    status = 0
    for path, content in headers.items():
        if not arguments.check:
            path.write_text(content, encoding="utf-8")
        elif not path.is_file() or path.read_text(encoding="utf-8") != content:
            print(f"generate_tables: {path.relative_to(PHY)} differs", file=sys.stderr)
            status = 1
    return status


if __name__ == "__main__":
    sys.exit(main())
