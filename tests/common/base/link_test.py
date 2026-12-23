"""Every program and library of this build binds its functions at the start (platform.md 6.1).

usage: link_test.py <build.ninja> <readelf> <program> [test]
"""

import re
import subprocess
import sys
import unittest
from pathlib import Path

NINJA, READELF, PROGRAM = sys.argv[1:4]
LINK = re.compile(r"^build (\S+).*?: \w+_(?:EXECUTABLE|SHARED_LIBRARY|SHARED_MODULE)_LINKER__.*\n"
                  r"((?:  .*\n)*)", re.M)


def linker_options(text):
    """What follows -z, however the compiler driver passes it on."""
    words = re.sub(r"-Wl,|-Xlinker[ =]|,", " ", text).split()
    return [option for flag, option in zip(words, words[1:]) if flag == "-z"]


class Link(unittest.TestCase):
    def test_every_link_command(self):
        commands = LINK.findall(Path(NINJA).read_text(encoding="utf-8"))
        self.assertIn(Path(PROGRAM).name, {Path(output).name for output, _ in commands})
        for output, variables in commands:
            with self.subTest(output=output):
                options = linker_options(variables)
                self.assertLessEqual({"relro", "now"}, set(options))
                self.assertFalse({"norelro", "lazy"} & set(options))

    def test_program(self):
        text = subprocess.run([READELF, "-W", "-l", "-d", PROGRAM], check=True, capture_output=True,
                              text=True).stdout
        self.assertIn("GNU_RELRO", text)
        if " INTERP " in text:  # static cross programs have no dynamic linker
            self.assertRegex(text, r"\(FLAGS\)\s+BIND_NOW")


if __name__ == "__main__":
    unittest.main(argv=[sys.argv[0], *sys.argv[4:]])
