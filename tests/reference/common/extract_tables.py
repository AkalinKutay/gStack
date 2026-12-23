#!/usr/bin/env python3
"""Rebuild the table modules of the reference model from the ETSI PDF files.

Usage: extract_tables.py --specs DIR [--check]

DIR holds the PDFs named in SPECS (https://www.etsi.org/deliver/etsi_ts/). The files are pinned by
SHA-256 because page numbers are fixed below. Words are read with their page coordinates
(`pdftotext -bbox`, poppler-utils), so a table cell is identified by position, not by spacing.
"""

import argparse
import hashlib
import html
import pathlib
import re
import subprocess
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent

SPECS = {
    "38.104": ("ts_138104v172300p.pdf", "TS 38.104 V17.23.0",
               "432437b366ff7cabe8b780b321ebff9f2850344059184a1a4198136ebae97340"),
    "38.211": ("ts_138211v171100p.pdf", "TS 38.211 V17.11.0",
               "a4612390e7af933379baaaaf96b771a4e2ace109afe2c05233d494c6a207c90d"),
    "38.212": ("ts_138212v171300p.pdf", "TS 38.212 V17.13.0",
               "9d1239af3725dccaefd6788a212420f3e4d10648060cc0ef2ed933b6706dad71"),
    "38.214": ("ts_138214v171600p.pdf", "TS 38.214 V17.16.0",
               "d9b523b49a65b427f5ca84eab4a29441c45047c9a8dab20bd64067a33bc1346f"),
}

WORD = re.compile(r'<word xMin="([\d.]+)" yMin="([\d.]+)" xMax="([\d.]+)" yMax="([\d.]+)">(.*?)</word>')
INTEGER = re.compile(r"^-?\d+$")


class Pdf:
    def __init__(self, directory, spec):
        name, self.title, digest = SPECS[spec]
        self.path = pathlib.Path(directory) / name
        self.digest = hashlib.sha256(self.path.read_bytes()).hexdigest()
        if self.digest != digest:
            sys.exit(f"{self.path}: SHA-256 differs from the pinned file")

    def words(self, page):
        """(x_left, y_centre, text) of every word of one PDF page."""
        out = subprocess.run(
            ["pdftotext", "-bbox", "-f", str(page), "-l", str(page), str(self.path), "-"],
            check=True, capture_output=True, encoding="utf-8").stdout
        return [(float(x0), (float(y0) + float(y1)) / 2, html.unescape(text))
                for x0, y0, _, y1, text in WORD.findall(out)]

    def lines(self, page, x_min=0.0, x_max=1e9):
        """Words of a page region grouped into rows, each row ordered left to right."""
        rows = []
        for x, y, text in sorted(self.words(page), key=lambda w: (w[1], w[0])):
            if not x_min <= x < x_max:
                continue
            if rows and abs(rows[-1][0] - y) < 2.5:
                rows[-1][1].append((x, text))
            else:
                rows.append((y, [(x, text)]))
        return [(y, [text for _, text in sorted(row)]) for y, row in rows]


def integers(tokens):
    return [int(t) for t in tokens] if all(INTEGER.match(t) for t in tokens) else None


def require(condition, message):
    if not condition:
        sys.exit(f"table extraction failed: {message}")


# --- TS 38.212 -------------------------------------------------------------------------------


def base_graph(pdf, pages, first_parity_column, rows):
    """Tables 5.3.2-2 and 5.3.2-3. The left half runs over both pages before the right half."""
    entries, labels = [], []
    for half, (x_min, x_max) in enumerate(((0, 300), (300, 600))):
        for page in pages:
            numeric = [(y, integers(tokens)) for y, tokens in pdf.lines(page, x_min, x_max)]
            numeric = [(y, values) for y, values in numeric if values]
            bottom = max(y for y, values in numeric if len(values) in (9, 10))
            for y, values in numeric:
                if y > bottom + 1:
                    break
                position = (half, page, y)
                if len(values) == 1:
                    labels.append((position, values[0]))
                elif len(values) == 10:
                    labels.append((position, values[0]))
                    entries.append((position, values[1], tuple(values[2:])))
                elif len(values) == 9:
                    entries.append((position, values[0], tuple(values[1:])))
    # Inside a row the column index increases; every row starts again below its predecessor's end.
    table, spans, row, previous = [], [], -1, 1 << 30
    for position, column, shifts in entries:
        if column <= previous:
            row += 1
            spans.append([position, position])
        previous = column
        spans[-1][1] = position
        table.append((row, column, shifts))
    require(row + 1 == rows, f"base graph has {row + 1} rows, expected {rows}")
    # The printed row index is centred on its group of columns: an independent check of the split.
    seen = set()
    for (half, page, y), label in labels:
        if label < rows:
            first, last = spans[label]
            require(first <= (half, page, y + 5) and (half, page, y - 5) <= last,
                    f"row label {label} is outside its row")
            seen.add(label)
    require(seen == set(range(rows)), "a row label is missing")
    for index in range(4, rows):
        last = [entry for entry in table if entry[0] == index][-1]
        require(last[1] == first_parity_column + index and last[2] == (0,) * 8,
                f"row {index} does not end with an identity block")
    return table


def tables_38212(pdf):
    lifting = {}
    for _, tokens in pdf.lines(21):
        match = re.match(r"^(\d) \{([\d, ]+)\}$", " ".join(tokens))
        if match:
            lifting[int(match.group(1))] = tuple(int(v) for v in match.group(2).split(","))
    require(sorted(lifting) == list(range(8)), "Table 5.3.2-1")

    polar = {}
    for page in (19, 20):
        for _, tokens in pdf.lines(page):
            values = integers(tokens)
            if values and len(values) == 16:
                polar.update(zip(values[0::2], values[1::2]))
    require(sorted(polar) == list(range(1024)), "Table 5.3.1.2-1 index")
    require(sorted(polar.values()) == list(range(1024)), "Table 5.3.1.2-1 is not a permutation")

    interleaver = {}
    for _, tokens in pdf.lines(16):
        values = integers(tokens)
        if values and len(values) in (10, 12):
            interleaver.update(zip(values[0::2], values[1::2]))
    require(sorted(interleaver) == list(range(164)), "Table 5.3.1.1-1 index")
    require(sorted(interleaver.values()) == list(range(164)), "Table 5.3.1.1-1 is not a permutation")

    basis = {}
    for _, tokens in pdf.lines(28):
        values = integers(tokens)
        if values and len(values) == 12:
            basis[values[0]] = tuple(values[1:])
    require(sorted(basis) == list(range(32)), "Table 5.3.3.3-1")

    sub_block = {}
    for _, tokens in pdf.lines(29):
        values = integers(tokens)
        if values and len(values) == 16:
            sub_block.update(zip(values[0::2], values[1::2]))
    require(sorted(sub_block) == list(range(32)), "Table 5.4.1.1-1 index")
    require(sorted(sub_block.values()) == list(range(32)), "Table 5.4.1.1-1 is not a permutation")

    lbrm = []
    for _, tokens in pdf.lines(33):
        match = re.match(r"^(?:Less than (\d+)|(\d+) to (\d+)|Larger than (\d+)) (\d+)$",
                         " ".join(tokens))
        if match:
            less, _, upper, larger, value = match.groups()
            limit = int(less) - 1 if less else int(upper) if upper else None
            require(limit is not None or larger, "Table 5.4.2.1-1")
            lbrm.append((limit, int(value)))
    require(len(lbrm) == 7, "Table 5.4.2.1-1")

    return [
        ("LIFTING_SIZES", "Table 5.3.2-1: set index i_LS -> lifting sizes Z",
         [lifting[i] for i in range(8)]),
        ("BASE_GRAPH_1", "Table 5.3.2-2: (row i, column j, V_ij for i_LS = 0..7)",
         base_graph(pdf, (23, 24), 22, 46)),
        ("BASE_GRAPH_2", "Table 5.3.2-3: (row i, column j, V_ij for i_LS = 0..7)",
         base_graph(pdf, (26, 27), 10, 42)),
        ("POLAR_SEQUENCE", "Table 5.3.1.2-1: Q_i in ascending order of reliability",
         [polar[i] for i in range(1024)]),
        ("POLAR_INTERLEAVER", "Table 5.3.1.1-1: Pi_IL_max(m)",
         [interleaver[i] for i in range(164)]),
        ("POLAR_SUB_BLOCK", "Table 5.4.1.1-1: P(i)", [sub_block[i] for i in range(32)]),
        ("SMALL_BLOCK_BASIS", "Table 5.3.3.3-1: M_i,0 .. M_i,10", [basis[i] for i in range(32)]),
        ("LBRM_PRB", "Table 5.4.2.1-1: (largest number of PRBs or None, n_PRB,LBRM)", lbrm),
    ]


def tables_38212_downlink(pdf):
    pattern = {}
    for _, tokens in pdf.lines(111):
        values = integers(tokens)
        if values and len(values) == 16:
            pattern.update(zip(values[0::2], values[1::2]))
    require(sorted(pattern) == list(range(32)), "Table 7.1.1-1 index")
    require(sorted(pattern.values()) == list(range(32)), "Table 7.1.1-1 is not a permutation")
    return [("PBCH_PAYLOAD_INTERLEAVER", "Table 7.1.1-1: G(j)", [pattern[j] for j in range(32)])]


# --- TS 38.211 -------------------------------------------------------------------------------


def tables_38211(pdf):
    phi = {}
    for page, length in ((21, 6), (22, 12), (23, 18), (24, 24)):
        rows = {}
        for _, tokens in pdf.lines(page):
            values = integers(tokens)
            if values and len(values) == length + 1:
                rows[values[0]] = tuple(values[1:])
        require(sorted(rows) == list(range(30)), f"Table 5.2.2.2 for length {length}")
        require(all(set(row) <= {-3, -1, 1, 3} for row in rows.values()), "phi(n) value")
        phi[length] = [rows[u] for u in range(30)]

    roots, columns = {}, 20
    for _, tokens in pdf.lines(52):
        match = re.match(r"^(\d+) – (\d+) ([\d -]+)$", " ".join(tokens))
        if match and int(match.group(1)) < 138:
            values = [int(v) for v in match.group(3).replace("-", " ").split()]
            first, last = int(match.group(1)), int(match.group(2))
            if first % columns == 0 and len(values) == last - first + 1 and max(values) < 139:
                roots.update(zip(range(first, last + 1), values))
    require(sorted(roots) == list(range(138)), "Table 6.3.3.1-4 index")
    require(sorted(roots.values()) == list(range(1, 139)), "Table 6.3.3.1-4 is not a permutation")

    ncs = {}
    for page in (54, 55, 56, 57):
        words = " ".join(text for _, _, text in pdf.words(page))
        if "6.3.3.1-7:" not in words:
            continue
        below = False
        for _, tokens in pdf.lines(page):
            below = below or "6.3.3.1-7:" in tokens
            values = integers(tokens)
            if below and values and len(values) == 4:
                ncs[values[0]] = values[1]
    require(sorted(ncs) == list(range(16)), "Table 6.3.3.1-7")

    return [
        ("LOW_PAPR_PHI", "Tables 5.2.2.2-1 to 5.2.2.2-4: M_ZC -> phi(n) for u = 0..29", phi),
        ("PRACH_ROOT_139", "Table 6.3.3.1-4: logical index i -> sequence number u, L_RA = 139",
         [roots[i] for i in range(138)]),
        ("PRACH_NCS_139", "Table 6.3.3.1-7: zeroCorrelationZoneConfig -> N_CS, L_RA = 139",
         [ncs[i] for i in range(16)]),
    ]


# --- TS 38.214 -------------------------------------------------------------------------------


def tables_38214(pdf):
    sizes = {}
    for _, tokens in pdf.lines(39):
        values = integers(tokens)
        if values and len(values) in (6, 8):
            sizes.update(zip(values[0::2], values[1::2]))
    require(sorted(sizes) == list(range(1, 94)), "Table 5.1.3.2-1 index")
    ordered = [sizes[i] for i in range(1, 94)]
    require(ordered == sorted(set(ordered)), "Table 5.1.3.2-1 is not increasing")
    return [("TBS_TABLE", "Table 5.1.3.2-1: TBS for N_info <= 3824, index 1..93", ordered)]


# --- TS 38.104 Annex A -----------------------------------------------------------------------

# FR1 tables with CP-OFDM: (table, PDF page, R*1024). Tables A.1 and A.2 print R = 1/3 and 2/3;
# their note 2 gives the target rate that produced the payload size. Table A.9-1 prints 682 in the
# column and 682.5 in its title and in MCS table 2 (TS 38.214 Table 5.1.3.1-2, index 20).
FRC_TABLES = (
    ("A.1-1", 308), ("A.1-1a", 308), ("A.2-1", 658), ("A.2-1a", 658), ("A.3-2", 193),
    ("A.3-2A", 193), ("A.3-4", 193), ("A.3-14", 193), ("A.4-2", 658), ("A.4-2A", 658),
    ("A.4-2B", 658), ("A.4-4", 658), ("A.5-2", 567), ("A.5-5", 567), ("A.8-1", 157),
    ("A.8-2", 157), ("A.9-1", 682.5),
)

FRC_ROWS = (
    ("tboms_slots", r"Number of TBoMS slots"),
    ("n_prb", r"Allocated resource"),
    ("symbols", r"(?:Data bearing )?CP-OFDM"),
    ("payload", r"Payload size"),
    ("tb_crc", r"Transport block CRC"),
    ("code_blocks", r"Number of code blocks"),
    ("cb_size", r"Code block size"),
    ("bits", r"Total number of bits"),
)

FRC_MODULATION = {"QPSK": 2, "16QAM": 4, "64QAM": 6, "256QAM": 8}


def frc_page(pdf, table, cache={}):
    if not cache:
        text = subprocess.run(["pdftotext", "-layout", str(pdf.path), "-"], check=True,
                              capture_output=True, encoding="utf-8").stdout
        for number, page in enumerate(text.split("\f"), 1):
            for name in re.findall(r"^\s*Table (A\.\d+-\d+[a-zA-Z]?): FRC parameters", page, re.M):
                cache[name] = number
    return cache[table]


def frc_table(pdf, table, rate):
    lines, inside = [], False
    page = frc_page(pdf, table)
    for candidate in (page, page + 1):
        for _, tokens in pdf.lines(candidate):
            text = " ".join(tokens)
            if text.startswith("Table A."):
                inside = text.startswith(f"Table {table}:")
            elif inside and text.startswith("NOTE 1"):
                inside = False
            elif inside:
                lines.append(tokens)
        if any(tokens[0] == "Total" for tokens in lines):
            break
    title = " ".join(" ".join(tokens) for tokens in lines[:4])
    layers = 2 if "2 transmission layers" in title else 1

    names, open_prefix = [], []
    for tokens in lines:
        found = [t for t in tokens if re.match(r"^(?:G-FR1-)?A\d+-\d+A?$", t)]
        names += [f"G-FR1-{t.replace('G-FR1-', '')}" for t in found]
        if open_prefix:  # Table A.2-1 breaks the name before its last number
            names += [prefix + number for prefix, number in zip(open_prefix, tokens)]
        open_prefix = [t for t in tokens if re.match(r"^G-FR1-A\d+-$", t)]
        if any(t.startswith("spacing") for t in tokens):
            break
    count = len(names)
    require(count > 1, f"Table {table}: no column names")

    def cells(tokens):
        tail = tokens[-count:]
        good = len(tail) == count and all(re.match(r"^(?:\d+|-)$", t) for t in tail)
        return tail if good and not (len(tokens) > count and tokens[-count - 1] == "Table") else None

    columns = [{"name": name, "table": table, "rate_x1024": rate, "layers": layers}
               for name in names]
    for tokens in lines:
        tail = tokens[-count:]
        if "Modulation" in tokens and all(t in FRC_MODULATION for t in tail):
            for column, value in zip(columns, tail):
                column["qm"] = FRC_MODULATION[value]
    for key, label in FRC_ROWS:
        for index, tokens in enumerate(lines):
            if re.match(label, " ".join(tokens)):
                values = next((v for v in map(cells, lines[index:index + 4]) if v), None)
                require(values, f"Table {table}: row '{label}' has no values")
                for column, value in zip(columns, values):
                    column[key] = int(value)
                break
        else:
            require(key == "tboms_slots", f"Table {table}: row '{label}' is missing")
            for column in columns:
                column[key] = 1
    require(all(len(column) == 5 + len(FRC_ROWS) for column in columns), f"Table {table}")
    return columns


def tables_38104(pdf):
    rows = [column for table, rate in FRC_TABLES for column in frc_table(pdf, table, rate)]
    require(len({row["name"] for row in rows}) == len(rows), "duplicate FRC name")
    return [("FRC", "Annex A, FR1 PUSCH with CP-OFDM; cb_size is K' of TS 38.212 5.2.2", rows)]


# --- Output ----------------------------------------------------------------------------------


def literal(value):
    if isinstance(value, dict) and not all(isinstance(k, str) for k in value):
        return ["{"] + [f"    {k}: [" if i == 0 else line
                        for k, rows in value.items()
                        for i, line in enumerate([""] + [f"        {r!r}," for r in rows] + ["    ],"])
                        ] + ["}"]
    if all(isinstance(v, int) for v in value):
        lines, line = ["["], "   "
        for item in value:
            if len(line) + len(f" {item},") > 100:
                lines.append(line)
                line = "   "
            line += f" {item},"
        return lines + [line, "]"]
    return ["["] + [f"    {item!r}," for item in value] + ["]"]


def render(pdf, tables):
    lines = [f'"""Tables of {pdf.title}. Generated by common/extract_tables.py; do not edit.',
             "", f"Source file: {pdf.path.name}", f"SHA-256: {pdf.digest}", '"""']
    for name, comment, value in tables:
        body = literal(value)
        lines += ["", f"# {comment}", f"{name} = {body[0]}"] + body[1:]
    return "\n".join(lines) + "\n"


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--specs", required=True, help="directory with the ETSI PDF files")
    parser.add_argument("--check", action="store_true", help="compare instead of writing")
    arguments = parser.parse_args()
    failed = False
    for spec, build, target in (("38.212", tables_38212, "coding/tables_38212.py"),
                                ("38.212", tables_38212_downlink, "downlink/tables_38212.py"),
                                ("38.214", tables_38214, "coding/tables_38214.py"),
                                ("38.104", tables_38104, "coding/frc_38104.py"),
                                ("38.211", tables_38211, "sequences/tables_38211.py")):
        pdf = Pdf(arguments.specs, spec)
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
