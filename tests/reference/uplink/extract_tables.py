#!/usr/bin/env python3
"""Rebuild the uplink table modules from the ETSI PDF files.

Usage: extract_tables.py --specs DIR [--check]

Same method and same pinned files as common/extract_tables.py, plus TS 38.213.
"""

import argparse
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from common import extract_tables as base
from common.extract_tables import integers, literal, require

base.SPECS["38.213"] = ("ts_138213v171400p.pdf", "TS 38.213 V17.14.0",
                        "6a702c3e3b321f94c637807018b5c86aee09e73a7f17499c675ef4693f1c19ad")


def section(pdf, page, first, last):
    """Rows of a page between the row starting with `first` and the row starting with `last`."""
    rows, inside = [], False
    for _, tokens in pdf.lines(page):
        text = " ".join(tokens)
        if inside and text.startswith(last):
            return rows
        if inside:
            rows.append(tokens)
        inside = inside or text.startswith(first)
    sys.exit(f"table extraction failed: page {page}, {first} .. {last}")


def cells(pdf, page, y_range, columns):
    """{row label: cell texts}; columns holds the left edges of the label and of every cell.

    Single digits printed as the subscript of l_0 lie below the row; they and the letter l are
    dropped, so a cell keeps the numbers that follow l_0, or "-".
    """
    words = sorted(w for w in pdf.words(page) if y_range[0] < w[1] < y_range[1])
    rows = []
    for _, y, text in sorted((w for w in words if w[0] < columns[1]), key=lambda w: (w[1], w[0])):
        if rows and y - rows[-1][0] < 2:
            rows[-1][1] += text
        else:
            rows.append([y, text])
    return {
        label: tuple(
            " ".join(text for x, y, text in words if left <= x < right and abs(y - row) < 2)
            for left, right in zip(columns[1:], (*columns[2:], 1e9)))
        for row, label in rows}


def numbers(cell):
    return None if cell == "-" else tuple(int(v) for v in re.findall(r"\d+", cell))


def pucch_format_1(pdf):
    def counts(page, first, last):
        rows = [integers(tokens) for tokens in section(pdf, page, first, last)]
        table = {row[0]: tuple(row[1:]) for row in rows if row and len(row) == 4}
        require(sorted(table) == list(range(4, 15)), f"PUCCH format 1 lengths on page {page}")
        return table

    data = counts(43, "Table 6.3.2.4.1-1:", "Table 6.3.2.4.1-2:")
    dmrs = counts(85, "Table 6.4.1.3.1.1-1:", "6.4.1.3.1.2")
    for length in range(4, 15):
        require(data[length][0] + dmrs[length][0] == length
                and sum(data[length][1:]) + sum(dmrs[length][1:]) == length,
                f"PUCCH format 1 with {length} symbols")

    sequences = {}
    for tokens in section(pdf, 43, "Table 6.3.2.4.1-2:", "6.3.2.4.2"):
        match = re.match(r"^(\d) ((?:\[[\d ]+\] ?|- ?)+)$", " ".join(tokens))
        if match:
            rows = re.findall(r"\[([\d ]+)\]", match.group(2))
            sequences[int(match.group(1))] = [tuple(map(int, row.split())) for row in rows]
    require(sorted(sequences) == list(range(1, 8)), "Table 6.3.2.4.1-2")
    for length, rows in sequences.items():
        require(all(len(row) == length for row in rows), "orthogonal sequence length")
    return data, dmrs, sequences


def pusch_dmrs(pdf):
    plain = cells(pdf, 79, (520, 700), (100, 150, 188, 228, 275, 330, 366, 408, 458))
    require(list(plain) == ["<4", *map(str, range(4, 15))]
            and all(cell == "-" or cell.startswith("l") for row in plain.values() for cell in row),
            "Table 6.4.1.1.3-3")
    positions = {}
    for label, row in plain.items():
        lengths = (1, 2, 3) if label == "<4" else (int(label),)
        for length in lengths:
            positions[length] = tuple(numbers(cell) for cell in row)

    hopping_cells = cells(pdf, 80, (523, 572),
                          (90, 130, 160, 192, 225, 260, 292, 325, 352, 385, 415, 445, 480))
    require(list(hopping_cells) == ["≤3", "4", "5,6", "7"], "Table 6.4.1.1.3-6")
    hopping = {}
    for lengths, row in zip(((1, 2, 3), (4,), (5, 6), (7,)), hopping_cells.values()):
        values = [numbers(cell) for cell in row]
        for length in lengths:
            hopping[length] = tuple(zip(values[0::2], values[1::2]))
    return positions, hopping


def prach(pdf):
    formats = {}
    for _, tokens in pdf.lines(51):
        match = re.match(r"^([ABC]\d) 139 .*kHz (?:(\d+) ⋅ )?2048 κ ⋅ 2 (\d+) κ ⋅ 2",
                         " ".join(tokens))
        if match:
            name, repetitions, prefix = match.groups()
            formats[name] = (int(repetitions or 1), int(prefix))
    require(len(formats) == 9, "Table 6.3.3.1-2")

    allocation = []
    for _, tokens in pdf.lines(56):
        if len(tokens) == 5 and tokens[0] in ("139", "839", "571", "1151"):
            allocation.append((int(tokens[0]), float(tokens[1]), *(int(t) for t in tokens[2:])))
    require(len(allocation) == 39, f"Table 6.3.3.2-1 has {len(allocation)} rows")

    occasions = {}
    for page in range(64, 69):
        for _, tokens in pdf.lines(page):
            # Row 15 (format 0) leaves the two cells empty that hold "-" in its neighbours.
            match = re.match(r"^(\d+) (\d|[ABC]\d(?:/B\d)?) (\d+) (\d) ([\d,]+) (\d+)"
                             r"(?: (\d|-) (\d|-))? (\d+)$", " ".join(tokens))
            if match:
                index, name, x, y, subframes, start, slots, count, duration = match.groups()
                occasions[int(index)] = (
                    name, int(x), int(y), tuple(int(v) for v in subframes.split(",")), int(start),
                    *(None if v in ("-", None) else int(v) for v in (slots, count)), int(duration))
    require(sorted(occasions) == list(range(263)), "Table 6.3.3.2-3 index")
    return formats, allocation, occasions


def tables_38211(pdf):
    data, dmrs, sequences = pucch_format_1(pdf)
    positions, hopping = pusch_dmrs(pdf)
    formats, allocation, occasions = prach(pdf)
    return [
        ("PUCCH1_DATA_SYMBOLS", "Table 6.3.2.4.1-1: PUCCH length -> N_SF,m' of the data symbols: "
         "(no hopping, hopping m' = 0, hopping m' = 1)", sorted(data.items())),
        ("PUCCH1_DMRS_SYMBOLS", "Table 6.4.1.3.1.1-1: the same for the DM-RS symbols",
         sorted(dmrs.items())),
        ("PUCCH1_SEQUENCES", "Table 6.3.2.4.1-2: N_SF -> phi(m) for i = 0, 1, ..", sequences),
        ("PUSCH_DMRS_POSITIONS", "Table 6.4.1.1.3-3: l_d -> positions after l_0 for mapping type A "
         "pos0 .. pos3 and type B pos0 .. pos3; None: not defined", sorted(positions.items())),
        ("PUSCH_DMRS_POSITIONS_HOPPING", "Table 6.4.1.1.3-6: l_d per hop -> (first hop, "
         "second hop) for (type A, l_0 = 2), (type A, l_0 = 3), (type B), each with pos0 and pos1",
         sorted(hopping.items())),
        ("PRACH_SHORT_FORMATS", "Table 6.3.3.1-2: format -> (N_u / (2048*kappa*2^-mu), "
         "N_CP^RA / (kappa*2^-mu))", sorted(formats.items())),
        ("PRACH_ALLOCATION", "Table 6.3.3.2-1: (L_RA, PRACH kHz, PUSCH kHz, N_RB^RA, k-bar)",
         allocation),
        ("PRACH_CONFIGURATIONS_TDD", "Table 6.3.3.2-3: index -> (format, x, y, subframes, starting "
         "symbol, slots per subframe, occasions per slot, duration)", sorted(occasions.items())),
    ]


def offsets(pdf, page):
    """Index and value columns; the reserved rows end the table."""
    values = {}
    for _, tokens in pdf.lines(page):
        if len(tokens) == 2 and tokens[0].isdigit() and re.match(r"^\d+\.\d+$", tokens[1]):
            values[int(tokens[0])] = tokens[1]
    require(sorted(values) == list(range(len(values))), f"offset table on page {page}")
    return [values[i] for i in range(len(values))]


def cyclic_shifts(pdf, page):
    """(one bit table, two bit table) as [(HARQ-ACK bits, m_CS)]."""
    result, keys = [], None
    for _, tokens in pdf.lines(page):
        text = " ".join(tokens)
        if text.startswith("HARQ-ACK Value"):
            keys = [tuple(int(v) for v in re.findall(r"\d", group))
                    for group in re.findall(r"\{[^}]*\}|\b\d\b", text)]
        elif keys and re.match(r"^CS = ", text):
            result.append(list(zip(keys, (int(v) for v in re.findall(r"= (\d+)", text)))))
            keys = None
    require([len(row) for row in result] == [2, 4], f"cyclic shift tables on page {page}")
    return result


def tables_38213(pdf):
    ack, csi = offsets(pdf, 139), offsets(pdf, 140)
    require((len(ack), len(csi)) == (21, 19), "Tables 9.3-1 and 9.3-2")
    without_sr, with_sr = cyclic_shifts(pdf, 120), cyclic_shifts(pdf, 127)
    return [
        ("BETA_OFFSET_HARQ_ACK", "Table 9.3-1: index -> beta_offset for HARQ-ACK", ack),
        ("BETA_OFFSET_CSI", "Table 9.3-2: index -> beta_offset for CSI part 1 and part 2", csi),
        ("PUCCH0_SHIFTS", "Tables 9.2.3-3 and 9.2.3-4: HARQ-ACK bits -> m_CS, no or negative SR",
         without_sr[0] + without_sr[1]),
        ("PUCCH0_SHIFTS_POSITIVE_SR", "Tables 9.2.5-1 and 9.2.5-2: HARQ-ACK bits -> m_CS, "
         "positive SR", with_sr[0] + with_sr[1]),
    ]


def render(pdf, tables):
    lines = [f'"""Tables of {pdf.title}. Generated by uplink/extract_tables.py; do not edit.',
             "", f"Source file: {pdf.path.name}", f"SHA-256: {pdf.digest}", '"""']
    for name, comment, value in tables:
        body = literal(value)
        lines += ["", *wrap(comment), f"{name} = {body[0]}"] + body[1:]
    return "\n".join(lines) + "\n"


def wrap(comment):
    lines, line = [], "#"
    for word in comment.split():
        if len(line) + 1 + len(word) > 100:
            lines.append(line)
            line = "#"
        line += f" {word}"
    return lines + [line]


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--specs", required=True, help="directory with the ETSI PDF files")
    parser.add_argument("--check", action="store_true", help="compare instead of writing")
    arguments = parser.parse_args()
    failed = False
    for spec, build, target in (("38.211", tables_38211, "uplink/tables_38211.py"),
                                ("38.213", tables_38213, "uplink/tables_38213.py")):
        pdf = base.Pdf(arguments.specs, spec)
        text = render(pdf, build(pdf))
        path = ROOT / target
        if arguments.check:
            same = path.exists() and path.read_text(encoding="utf-8") == text
            print(f"{target}: {'identical' if same else 'DIFFERS'}")
            failed |= not same
        else:
            path.write_text(text, encoding="utf-8")
            print(f"{target}: written")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
