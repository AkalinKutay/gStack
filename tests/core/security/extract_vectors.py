#!/usr/bin/env python3
"""Extract the official test data for vectors_3gpp.txt from the text of the specifications.

  extract_vectors.py <directory> > vectors_3gpp.txt

The directory holds 35.207.txt, 35.208.txt, 35.232.txt, 35.233.txt (all V17.0.0) and 33.501.txt
(V17.16.0): pdftotext -layout of the PDF files of
https://www.etsi.org/deliver/etsi_ts/135200_135299/ and
https://www.etsi.org/deliver/etsi_ts/133500_133599/133501/17.16.00_60/

Output, one vector per line: <kind> <document>/<clause> <name>=<octets in hex>...
  aes       key in out                                                E[in] with the key
  milenage  k rand sqn amf op opc f1 f1s f2 f3 f4 f5 f5s              s: the star of f1*, f5*
  keccak    in out                                                    one permutation, 200 octets
  tuak      k rand top topc iterations, then sqn amf f1 f1s, or f2 f3 f4 f5 f5s, or all
  ecies     scheme private_key public_key shared plaintext ciphertext enc_key [icb] mac_key mac
"""

import re
import sys
from pathlib import Path

HEADER = re.compile(r"^\s*3GPP TS [\d.]+ version .*$|^\s*ETSI\s*$")
SECTION = re.compile(r"^\s{0,6}(\d+(?:\.\d+)+)\.?\s{2,}\S|^\s{0,6}(\d+\.\d+)\. Test Set")
STAR = {"f1*": "f1s", "f5*": "f5s"}


def read(directory, number, version):
    text = (directory / f"{number}.txt").read_text(encoding="utf-8")
    if f"V{version}" not in text.splitlines()[0]:
        sys.exit(f"{number}.txt is not V{version}")
    return [line for line in text.replace("\f", "\n").splitlines() if not HEADER.match(line)]


def clauses(lines):
    """Body text of each numbered clause; the table of contents comes first and is replaced."""
    result, name = {}, None
    for line in lines:
        match = SECTION.match(line)
        if match and not re.search(r"\.{5}", line):
            name = match.group(1) or match.group(2)
            result[name] = []
        elif name:
            result[name].append(line)
    return result


def words(text):
    return re.findall(r"\b[0-9a-f]{4,8}\b", text)


def emit(kind, source, **values):
    fields = [f"{name}={value}" for name, value in values.items()]
    print(kind, source, *fields)


def checked(value, digits):
    if not re.fullmatch(f"[0-9a-f]{{{digits}}}", value):
        sys.exit(f"expected {digits} digits: {value!r}")
    return value


def after(pattern, body, digits):
    """The hexadecimal value behind the pattern, spaces removed."""
    for line in body:
        match = re.match(rf"\s*{pattern}\s+(.*)$", line)
        if match:
            return checked("".join(match.group(1).split()), digits)
    sys.exit(f"{pattern} not found")


def ts_35_207(directory):
    parts = clauses(read(directory, "35.207", "17.0.0"))
    for test in range(1, 7):
        body = parts[f"3.{test + 2}"]
        emit("aes", f"35.207/3.{test + 2}", key=after("Key:", body, 32),
             **{"in": after("Plaintext:", body, 32), "out": after("Ciphertext:", body, 32)})
    for test in range(1, 7):
        f1, f2, f4 = (parts[f"{clause}.{test + 2}"] for clause in (4, 5, 6))
        source = f"35.207/4.{test + 2},5.{test + 2},6.{test + 2}"
        k = after("K:", f1, 32)
        rand = after("RAND:", f1, 32)
        op = after("OP:", f1, 32)
        for other in (f2, f4):
            assert (k, rand, op) == tuple(after(n, other, 32) for n in ("K:", "RAND:", "OP:"))
        opc = after("OPC", f1, 32)

        def row(body, letter, *digits):
            text = "".join(next(line for line in body if re.match(rf"\s*{letter}\s", line))
                           .split()[1:])
            checked(text, sum(digits))
            values = []
            for size in digits:
                values.append(text[:size])
                text = text[size:]
            return values

        temp = after("Value after 1st encryption", f1, 32)
        pairs = [(after("Input to 2nd encryption", f1, 32),
                  after("Output of 2nd encryption", f1, 32))]
        for body in (f2, f4):
            assert row(body, "a", 32) == [opc]
            pairs += zip(row(body, "c", 32, 32), row(body, "d", 32, 32))
        rand_opc = f"{int(rand, 16) ^ int(opc, 16):032x}"
        for block, out in [(rand_opc, temp)] + pairs:
            emit("aes", source, key=k, **{"in": block, "out": out})
        res, ak, ck = row(f2, "e", 16, 12, 32)
        ik, ak_star = row(f4, "e", 32, 12)
        emit("milenage", source, k=k, rand=rand, sqn=after("SQN:", f1, 12),
             amf=after("AMF:", f1, 4), op=op, opc=opc, f1=after("Value of f1", f1, 16),
             f1s=after(r"Value of f1\*", f1, 16), f2=res, f3=ck, f4=ik, f5=ak, f5s=ak_star)


def ts_35_208(directory):
    parts = clauses(read(directory, "35.208", "17.0.0"))
    rows = [words(line) for line in parts["3.3.2"]]
    rows = [row for row in rows if len(row) == 6]
    assert len(rows) == 40
    for first, second in zip(rows[::2], rows[1::2]):
        plain, cipher, key = ("".join(first[i:i + 2] + second[i:i + 2]) for i in (0, 2, 4))
        emit("aes", "35.208/3.3.2", key=key, **{"in": plain, "out": cipher})
    sizes = {"K": 32, "RAND": 32, "SQN": 12, "AMF": 4, "OP": 32, "OPC": 32, "f1": 16, "f1*": 16,
             "f2": 16, "f3": 32, "f4": 32, "f5": 12, "f5*": 12}
    for test in range(1, 21):
        values = {}
        for line in parts[f"4.3.{test}"]:
            fields = line.replace(":", " ").split()
            # Set 1 is there in binary, too.
            if fields and fields[0] in sizes and not any(len(f) == 8 and set(f) <= set("01")
                                                         for f in fields[1:]):
                values[STAR.get(fields[0], fields[0].lower())] = checked("".join(fields[1:]),
                                                                         sizes[fields[0]])
        assert len(values) == len(sizes), (test, values)
        order = [STAR.get(name, name.lower()) for name in sizes]
        emit("milenage", f"35.208/4.3.{test}", **{name: values[name] for name in order})


def tuak_values(body):
    values = {}
    for line in body:
        match = re.match(r"\s*(K|RAND|SQN|AMF|TOP|TOPc|f[1-5]\*?):\s+([0-9a-f]+)\s*$", line)
        if match:
            name = STAR.get(match.group(1), match.group(1).lower())
            values.setdefault(name, match.group(2))  # 35.233 set 4 comes in binary after that
        match = re.search(r"KeccakIterations = (\d)", line)
        if match:
            values["iterations"] = f"{int(match.group(1)):02x}"
    return values


def keccak_pairs(source, body):
    """IN and OUT blocks; with two iterations the block between them is both."""
    label, octets, before = None, [], None
    for line in body:
        if re.fullmatch(r"\s*(?:IN|OUT|OUT/IN)\b.*:\s*", line):
            label, octets = line.split()[0].rstrip(":"), []
        elif label and re.fullmatch(r"\s*(?:[0-9a-f]{2}\s*)+", line):
            octets += line.split()
            if len(octets) == 200:
                block = "".join(octets)
                if label != "IN":
                    emit("keccak", source, **{"in": before, "out": block})
                before, label = block, None
        elif label and line.strip():
            sys.exit(f"{source}: {line!r} inside a block")


def ts_35_232(directory):
    parts = clauses(read(directory, "35.232", "17.0.0"))
    for clause in ("5", "6", "7"):
        for test in range(3, 9):
            body, source = parts[f"{clause}.{test}"], f"35.232/{clause}.{test}"
            keccak_pairs(source, body)
            if clause != "5":
                emit("tuak", source, **tuak_values(body))


def ts_35_233(directory):
    parts = clauses(read(directory, "35.233", "17.0.0"))
    for test in range(3, 9):
        emit("tuak", f"35.233/6.{test}", **tuak_values(parts[f"6.{test}"]))


def ts_33_501(directory):
    lines = read(directory, "33.501", "17.16.0")
    starts = [i for i, line in enumerate(lines) if re.match(r"C\.4\.[34]\.[12]\s+\S", line)][-4:]
    starts.append(next(i for i in range(starts[-1], len(lines)) if lines[i].startswith("Annex D")))
    for scheme, first, last in ((1, *starts[0:2]), (1, *starts[1:3]), (2, *starts[2:4]),
                                (2, *starts[3:5])):
        text = " ".join(lines[first:last]).lower()

        def value(label, digits):
            match = re.search(rf"{label}[^']*'([0-9a-f ]+)'", text)
            if not match:
                sys.exit(f"{lines[first]}: no {label}")
            return checked(match.group(1).replace(" ", ""), digits)

        plain = value("plaintext(?: |-)block:", "10,34")  # 5 or 17 octets
        fields = {
            "scheme": f"{scheme:02x}",
            "private_key": value("home network private key", 64),
            # Profile B prints the key of the home network first, both compressed.
            "public_key": value(r"eph\. public key:", 64) if scheme == 1 else
            re.findall(r"compressed: '(0[23][0-9a-f]{64})'", text)[-1],
            "shared": value(r"eph\. shared key", 64),
            "plaintext": plain,
            "ciphertext": value("cipher-text vaue", len(plain)),
            "enc_key": value(r"eph\. enc\. key", 32),
            "mac_key": value(r"eph\. mac key", 64),
            "mac": value("mac-tag value", 16),
        }
        if "icb:" in text:
            fields["icb"] = value("icb:", 32)
        emit("ecies", "33.501/" + lines[first].split()[0], **fields)


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    print("# Generated by extract_vectors.py; the format is described there.")
    for document in (ts_35_207, ts_35_208, ts_35_232, ts_35_233, ts_33_501):
        document(Path(sys.argv[1]))


main()
