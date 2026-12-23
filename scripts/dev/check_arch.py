#!/usr/bin/env python3
"""Checks the architecture limits and the dependency direction (platform.md 3.5, 5.1).

usage: check_arch.py [--root DIR]

Kernel suffixes come from cmake/arch_*.cmake and the dependency direction from cmake/layers.cmake,
so the build and this check cannot disagree. Prints file:line: message; exit status 1 on a finding.
"""

import argparse
import os
import re
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
# File types below src/. Any other type is an error: a header the check does not read hides code.
CODE = {".h", ".cpp", ".cu"}
OTHER = {".cmake", ".py", ".pyc", ".sql"}
SKIP_IN_ROOT = {"build", "docs", "plan"}

ARCH = ("src/common/arch/",)
SIMD = ("src/common/simd/",)
CUDA_FILE = "src/phy/cuda/cuda_runtime.cu"

TOKEN = re.compile(
    r"""//[^\n]*|/\*.*?\*/                                  # comments
      |R"(?P<delim>[^()\s\\]*)\(.*?\)(?P=delim)"           # raw strings
      |"(?:\\.|[^"\\\n])*"
      |(?<![0-9a-fA-F])'(?:\\[^'\n]+|\\'|[^'\\\n])'        # not the digit separator
    """,
    re.S | re.X,
)
SPLICE = re.compile(r"(?:[^\n]*\\[ \t]*\n)+[^\n]*")
INCLUDE = re.compile(r"^[ \t]*(?:#|%:)[ \t]*(include_next|include|import)\b[ \t]*([^\n]*)", re.M)
HEADER_NAME = re.compile(r'(")([^"\n]+)"|(<)([^>\n]+)>')

VECTOR_HEADER = re.compile(r"^(\w*intrin|arm_neon|arm_acle|arm_sve)\.h$")
# The mnemonics of arm_neon.h: other names that start with v (value_u8, varint_u32) are ours.
NEON_FAMILY = (
    r"v(?:a(?:b[ads]|dd|es|nd)|b(?:cax|f[dm]|ic|sl)|c(?:a[dgl]|eq|g[et]|l[estz]|mla|nt|ombine|opy"
    r"|reate|vt)|d(?:iv|ot|up)|e(?:or|xt)|fm|get|h(?:add|sub)|ld[1-4ar]"
    r"|m(?:ax|in|l[as]|mla|ov|ul|vn)|neg|or[nr]|p(?:ad|max|min)"
    r"|q(?:abs|add|dm|mov|neg|r?dml|r?dmul|r?sh|sub|tb[lx])"
    r"|r(?:add|ax|bit|ec[px]|einterpret|ev|had|nd|sh|sq|sra|sub)|s(?:et|ha|h[lr]|li|m[34]|q|r[ai]"
    r"|t[1-4lr]|ub|udot)|t(?:b[lx]|rn|st)|u(?:qadd|sdot|smm|zp)|xar|zip)"
)
VECTOR_CODE = re.compile(
    r"\b(?:_mm(?:256|512)?_(?!pause\b)\w+|__m(?:64|128|256|512)\w*|__mmask\d+"
    r"|__builtin_(?:ia32|neon|aarch64)_\w+"
    r"|(?:u?int|float|poly|bfloat)\d+x\d+(?:x\d)?_t"
    r"|" + NEON_FAMILY + r"[a-z0-9]*(?:_[a-z0-9]+)*_(?:[supf]|bf)\d+(?:_x[234])?(?=\s*\())"
)
CPU_HEADER = re.compile(r"^cpuid\.h$")
CPU_CODE = re.compile(
    r"\b(?:__cpuid\w*|__get_cpuid\w*|__rdtscp?|__builtin_ia32_rdtscp?|__builtin_cpu_\w+|_mm_pause"
    r"|__builtin_ia32_pause|asm|__asm|__asm__)\b"
)
ARCH_MACRO = re.compile(
    r"\b(?:__x86_64__|__x86_64|__amd64__|__i386__|__aarch64__|__arm64__|__arm__|__ARM_\w+|__AVX\w+"
    r"|__SSE\w+|__(?:FMA|BMI2?|AES|VAES|GFNI|PCLMUL|VPCLMULQDQ)__)\b"
)
# #pragma and _Pragma, and a target attribute with a literal argument wherever it is written.
TARGET_TEXT = re.compile(
    r"\bGCC\s+target\b|\bclang\s+attribute\b"
    r"|\b(?:__)?target(?:_clones|_version)?(?:__)?\s*\(\s*(?:u8|[LuU])?R?\""
)
ATTRIBUTE = re.compile(r"\b__attribute(?:__)?\s*\(|\[\s*\[")
TARGET_NAME = re.compile(r"\b(?:__)?target(?:_clones|_version)?(?:__)?\b")
VENDOR_NAME = re.compile(r"\b(?:__)?(?:gnu|clang)(?:__)?\b")
CUDA_HEADER = re.compile(r"^(?:cuda/|cuda[^/]*\.h(?:pp)?$)")
CUDA_CODE = re.compile(r"\bcuda[A-Z]\w*")
ARCH_FLAG = re.compile(r"(?<![\w-])-m(?:arch|tune|cpu)=\S*")
# GCC has no -m option with an underscore; libFuzzer has -max_total_time.
MACHINE_FLAG = re.compile(r"(?<![\w-])-m[a-z0-9][a-z0-9.=+-]*(?!\w)")


def read_cmake_sets(files, prefix):
    pattern = re.compile(r"^set\(" + prefix + r"(\w+)\s*([^)]*)\)", re.M)
    found = {}
    for file in files:
        for name, value in pattern.findall(file.read_text(encoding="utf-8")):
            found[name] = value.replace('"', "").split()
    return found


ARCH_SUFFIXES = read_cmake_sets(REPO.glob("cmake/arch_*.cmake"), "GSTACK_ARCH_SUFFIXES_")
LAYER_DEPS = read_cmake_sets([REPO / "cmake/layers.cmake"], "GSTACK_LAYER_DEPS_")
KERNEL_FILE = re.compile(r"_(?:" + "|".join(sum(ARCH_SUFFIXES.values(), [])) + r")\.cpp$")


def blank(match):
    return re.sub(r"[^\n]", " ", match.group())


def splice(text):
    """Joins continued lines as the compiler does; later lines keep their numbers."""
    def join(match):
        lines = re.split(r"\\[ \t]*\n", match.group())
        return "".join(lines) + "\n" * (len(lines) - 1)

    return SPLICE.sub(join, text)


def enclosed(code, start):
    """The text inside the bracket at start."""
    depth = 0
    for position in range(start, len(code)):
        if code[position] in "([{":
            depth += 1
        elif code[position] in ")]}":
            depth -= 1
            if depth == 0:
                return code[start + 1:position]
    return code[start + 1:]


def strip(text):
    """Returns the text without comments, and without comments and string literals."""
    no_comments = TOKEN.sub(lambda m: blank(m) if m.group().startswith("/") else m.group(), text)
    return no_comments, TOKEN.sub(blank, no_comments)


class Checker:
    def __init__(self, root):
        self.root = root
        self.findings = []

    def report(self, path, text, position, message):
        line = text.count("\n", 0, position) + 1
        self.findings.append(f"{path}:{line}: {message}")

    def search(self, path, text, pattern, message):
        for match in pattern.finditer(text):
            self.report(path, text, match.start(), f"{match.group().strip()}: {message}")

    def check_include(self, path, text, match):
        def report(message):
            self.report(path, text, match.start(), message)

        directive, operand = match.groups()
        header = HEADER_NAME.match(operand)
        if directive != "include" or not header:
            report(f"#{directive} {operand.strip()}: only #include with a literal name")
            return
        quote, name = [group for group in header.groups() if group]
        if name.startswith("/"):
            report(f"{name}: absolute path")
            return

        # The lookup of the compiler: next to the file (quotes only), then below src/.
        places = [os.path.join("src", name)]
        if quote == '"':
            places.insert(0, os.path.join(os.path.dirname(path), name))
        places = [os.path.normpath(place) for place in places]
        existing = [place for place in places if (self.root / place).is_file()]

        layer = path.split("/")[1]
        allowed = LAYER_DEPS.get(layer, []) + [layer]
        for place in existing[:1] or places:
            top, _, rest = place.partition("/")
            known = top == "src" and "/" in rest and rest.split("/")[0] in LAYER_DEPS
            if known and not any(rest.startswith(dep + "/") for dep in allowed):
                report(f"{name}: src/{layer} may include only {', '.join(sorted(allowed))} (3.5)")
                return
            if existing and top != "src":
                report(f"{name}: outside of src/")
                return
        if existing:
            return

        base = name.split("/")[-1]
        kernel = path.startswith(ARCH + SIMD) or KERNEL_FILE.search(path)
        if VECTOR_HEADER.match(base) and not kernel:
            report(f"{name}: only in kernels and src/common/simd (5.1)")
        elif CPU_HEADER.match(base) and not path.startswith(ARCH):
            report(f"{name}: only in src/common/arch (5.1)")
        elif CUDA_HEADER.match(name) and path != CUDA_FILE:
            report(f"{name}: only in {CUDA_FILE} (5.1)")

    def check_target(self, path, no_comments, code):
        found = {no_comments.count("\n", 0, match.start())
                 for match in TARGET_TEXT.finditer(no_comments)}
        for match in ATTRIBUTE.finditer(code):
            inside = enclosed(code, match.end() - 1 if match.group()[-1] == "(" else match.start())
            vendor = match.group()[0] == "_" or VENDOR_NAME.search(inside)
            if vendor and TARGET_NAME.search(inside):
                found.add(code.count("\n", 0, match.start()))
        for line in sorted(found):
            self.findings.append(
                f"{path}:{line + 1}: target: flags belong to cmake/arch_*.cmake (5.1)")

    def check_code(self, path, text):
        no_comments, code = strip(splice(text))
        if path.split("/")[1] not in LAYER_DEPS or path.count("/") < 2:
            self.findings.append(f"{path}:1: not in a directory of platform.md 9")
            return
        if path.endswith(".cu") and path != CUDA_FILE:
            self.findings.append(f"{path}:1: the only .cu file is {CUDA_FILE} (5.1)")
        for match in INCLUDE.finditer(no_comments):
            self.check_include(path, no_comments, match)
        in_arch = path.startswith(ARCH)
        if not in_arch:
            self.search(path, code, CPU_CODE, "only in src/common/arch (5.1)")
            if not path.startswith(SIMD):
                self.search(path, code, ARCH_MACRO,
                            "only in src/common/arch and src/common/simd (5.1)")
                if not KERNEL_FILE.search(path):
                    self.search(path, code, VECTOR_CODE,
                                "only in kernels and src/common/simd (5.1)")
        self.check_target(path, no_comments, code)
        if path != CUDA_FILE:
            self.search(path, code, CUDA_CODE, f"only in {CUDA_FILE} (5.1)")

    def check_flags(self, path, text):
        if re.fullmatch(r"cmake/arch_\w+\.cmake", path):
            return
        if path.endswith((".cmake", "CMakeLists.txt")):
            text = re.sub(r"#[^\n]*", blank, text)
            pattern = MACHINE_FLAG
        elif path == "CMakePresets.json":
            pattern = MACHINE_FLAG
        else:
            pattern = ARCH_FLAG  # -m is a common option of other shell commands
        self.search(path, text, pattern, "flags belong to cmake/arch_*.cmake (5.1)")

    def check_file(self, path):
        name, suffix = os.path.basename(path), os.path.splitext(path)[1]
        source = path.startswith("src/")
        if source and os.path.islink(self.root / path):
            self.findings.append(f"{path}:1: symbolic link below src/")
        elif source and suffix in CODE:
            self.check_code(path, (self.root / path).read_text(encoding="utf-8"))
        elif (suffix in (".cmake", ".sh", ".yml", ".yaml")
              or name in ("CMakeLists.txt", "CMakePresets.json")):
            self.check_flags(path, (self.root / path).read_text(encoding="utf-8"))
        elif source and suffix not in OTHER:
            self.findings.append(f"{path}:1: unknown file type; C++ files are .h and .cpp (8.1)")

    def run(self):
        for directory, subdirs, files in os.walk(self.root):
            relative = os.path.relpath(directory, self.root)
            if relative == ".":
                subdirs[:] = [d for d in subdirs
                              if d == ".github" or not (d in SKIP_IN_ROOT or d.startswith("."))]
            subdirs.sort()
            links = [d for d in subdirs if os.path.islink(os.path.join(directory, d))]
            for name in sorted(files + links):
                self.check_file(os.path.normpath(os.path.join(relative, name)))
        return self.findings


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--root", type=Path, default=REPO, help="default: this repository")
    findings = Checker(parser.parse_args().root.resolve()).run()
    print("\n".join(findings) if findings else "check_arch: ok")
    return 1 if findings else 0


if __name__ == "__main__":
    sys.exit(main())
