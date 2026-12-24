"""usage: log_compile_test.py <compiler> <src directory>

GSTACK_LOG statements that must or must not compile (platform.md 4.4)."""

import re
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

COMPILER, SRC = sys.argv[1:3]
SOURCE = """#include <fmt/format.h>
#include <fmt/ranges.h>
#include "common/crypto/secret.h"
#include "common/log/log.h"
enum class Cause : unsigned char {{ timer }};
void f(int number, bool flag, double real, Cause cause, std::string_view text,
       const std::string& string, const char* pointer, const gstack::crypto::Key128& key,
       const gstack::crypto::SecretBytes<48>& secret) {{
  static_cast<void>(sizeof(number) + sizeof(flag) + sizeof(real) + sizeof(cause) + sizeof(text) +
                    sizeof(string) + sizeof(pointer) + sizeof(key) + sizeof(secret));
  {statement}
}}
"""
WRONG_TYPE = "log arguments are numbers, bool, enums and std::string_view"


class LogCompile(unittest.TestCase):
    def compile(self, statement, *options, rt_debug=1):
        return subprocess.run(
            [COMPILER, "-std=c++20", "-I", SRC, f"-DGSTACK_LOG_RT_DEBUG={rt_debug}",
             "-DGSTACK_BUFFER_CHECK=0", "-x", "c++", "-", *options],
            input=SOURCE.format(statement=statement), capture_output=True, text=True)

    def test_allowed(self):
        result = self.compile(
            'GSTACK_LOG(phy, warn, "no arguments");'
            'GSTACK_LOG(phy, warn, "a={} b={} c={:.1f} d={} e={:>9}", number, flag, real, cause, text);'
            # 13 * 8 = 104 of the 108 bytes
            'GSTACK_LOG(phy, warn, "' + "{} " * 13 + '"' + ", real" * 13 + ");", "-fsyntax-only")
        self.assertEqual(result.returncode, 0, result.stderr)

    def assert_rejected(self, statement, reason, **options):
        with self.subTest(statement):
            result = self.compile(statement, "-fsyntax-only", **options)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn(reason, result.stderr)

    def test_other_types(self):
        # Every type fails for itself, so one run of the compiler shows them all. Keys are the
        # reason for the closed list of types.
        arguments = ["key", "secret", "key.data()", "key.bytes()", "&key", "string", "pointer",
                     '"literal"', "nullptr", "&number"]
        result = self.compile("\n".join(f'GSTACK_LOG(core, info, "x={{}}", {argument});'
                                        for argument in arguments), "-fsyntax-only")
        self.assertEqual(len(re.findall(f"error: .*{WRONG_TYPE}", result.stderr)), len(arguments),
                         result.stderr)
        first = SOURCE[:SOURCE.index("{statement}")].count("\n") + 1
        for line, argument in enumerate(arguments, first):
            self.assertIn(f"<stdin>:{line}:", result.stderr, argument)

    def test_secrets_with_the_library_below(self):
        for argument in ("key", "secret"):
            self.assert_rejected(f'static_cast<void>(fmt::format("{{}}", {argument}));', "format")

    def test_format(self):
        self.assert_rejected('GSTACK_LOG(phy, warn, "{} {}", number);', "format")
        self.assert_rejected('GSTACK_LOG(phy, warn, "{:s}", number);', "format")
        self.assert_rejected('GSTACK_LOG(phy, warn, "{", number);', "format")
        self.assert_rejected('GSTACK_LOG(phy, warn, "' + "{} " * 14 + '"' + ", real" * 14 + ");",
                             "log arguments need more than 128 bytes")
        # Also where the message itself is left out.
        self.assert_rejected('GSTACK_LOG(phy, debug, "{:s}", number);', "format", rt_debug=0)

    def test_debug_messages_of_real_time_modules(self):
        real_time = ["radio", "phy", "mac", "rlc", "pdcp", "gnb"]
        other = ["common", "rrc", "ngap", "core"]
        messages = [(module, level) for module in real_time + other
                    for level in ("trace", "debug", "info")]
        verbose = {(module, level) for module in real_time for level in ("trace", "debug")}
        statements = "".join(f'GSTACK_LOG({module}, {level}, "{module}-{level} {{}}", number);'
                             for module, level in messages)
        for rt_debug, left_out in ((1, set()), (0, verbose)):
            with self.subTest(rt_debug=rt_debug), tempfile.TemporaryDirectory() as directory:
                file = Path(directory) / "x.o"
                result = self.compile(statements, "-O1", "-c", "-o", str(file), rt_debug=rt_debug)
                self.assertEqual(result.returncode, 0, result.stderr)
                code = file.read_bytes()
                self.assertEqual({(module, level) for module, level in messages
                                  if f"{module}-{level} ".encode() not in code}, left_out)


if __name__ == "__main__":
    unittest.main(argv=sys.argv[:1])
