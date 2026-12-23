#!/usr/bin/env python3
"""Copy the message tables of TS 24.501 into the text file that tables_test.cpp compares with.

  pdftotext -layout ts_124501v171801p.pdf 24501.txt
  extract_tables.py 24501.txt > tables_24501.txt

https://www.etsi.org/deliver/etsi_ts/124500_124599/124501/17.18.01_60/ts_124501v171801p.pdf
Only the messages of core-network.md 2.1. Nothing here is typed in by hand but the list of clauses.

  message|<clause>|<name>|<direction>|<message type in hex>
  ie|<IEI>|<name>|<presence>|<format>|<length>      without the elements of the header
"""

import re
import sys

MM = [1, 2, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 25, 26, 27, 29]
SM = [1, 2, 3, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16]
CLAUSES = [f"8.2.{i}" for i in MM] + [f"8.3.{i}" for i in SM]

ROW = re.compile(r"^(?P<text>.*\S)\s+(?P<presence>[MOC])\s+(?P<format>V|LV|TV|TLV|LV-E|TLV-E)\s+"
                 r"(?P<length>\S+)$")
REFERENCE = re.compile(r"(?<![\w.])9\.\d+(\.\d+)*[A-Z]?$")
FURNITURE = re.compile(r"ETSI|^3GPP TS 24\.501|^\s*$")


def message_types(lines):
    types = {}
    for line in lines:
        match = re.match(r"^\s*((?:[01]\s+){8})(\S.*)$", line)
        if match:
            code = int(re.sub(r"\s", "", match[1]), 2)
            if 0x41 <= code <= 0x6D or 0xC1 <= code <= 0xDB:
                types[match[2].strip().lower().replace("-", " ")] = code
    return types


def rows(lines):
    """Rows of one table; lines starts after its caption and goes on after its end."""
    table = []
    for line in lines:
        line = line.rstrip()
        if re.match(r"^\s*(NOTE|8\.[23]\.)", line):
            break
        if not FURNITURE.search(line) and "Type/Reference" not in line:
            table.append(line)
    found = []
    column = 0
    for i, line in enumerate(table):
        row = ROW.match(line)
        if row:
            # The reference stands below the type, in the same column.
            column = next(m.start() for m in map(REFERENCE.search, table[i + 1:]) if m)
            iei = re.match(r"^\s*([0-9A-F]{2}|[0-9A-F]-)\s+", line)
            text = line[iei.end() if iei else 0:column]
            if line[column - 1] != " ":  # a long name moves the type: drop the word that is cut
                text = text.rpartition(" ")[0]
            found.append([iei[1] if iei else "", text.strip(), row["presence"], row["format"],
                          row["length"]])
        elif found:
            found[-1][1] = (found[-1][1] + " " + line[:column].strip()).strip()
    return found


def main():
    with open(sys.argv[1], encoding="utf-8") as file:
        lines = file.read().replace("\f", "\n").split("\n")
    body = max(i for i, line in enumerate(lines) if re.match(r"^8\.1\s+Overview", line))
    lines = lines[body:]
    types = message_types(lines)
    for clause in CLAUSES:
        start = next(i for i, line in enumerate(lines) if re.match(re.escape(clause) + r"\s", line))
        title = re.sub(r"\s+", " ", lines[start][len(clause):]).strip().lower()
        title = title.replace("de-registration", "deregistration").replace("originating "
                              "deregistration", "originating").replace("terminated "
                              "deregistration", "terminated")
        direction = next(line for line in lines[start:] if "Direction:" in line).split(":")[1]
        caption = next(i for i in range(start, len(lines))
                       if re.search(r"Table .*message content$", lines[i].rstrip()))
        name = re.search(r": (.*) message content", lines[caption])[1]
        print("message", clause, name, direction.strip(), f"{types[title]:02X}", sep="|")
        for iei, text, presence, form, length in rows(lines[caption + 1:])[4:]:
            print("ie", iei, text, presence, form, length, sep="|")


if __name__ == "__main__":
    main()
