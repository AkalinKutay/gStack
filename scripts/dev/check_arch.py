#!/usr/bin/env python3
"""Checks the architecture limits and the dependency direction (platform.md 3.5, 5.1).

usage: check_arch.py [--root DIR]

Kernel suffixes come from cmake/arch_*.cmake, the dependency direction from cmake/layers.cmake and
the module boundaries of the core (core-network.md 8.2), the PHY (phy.md 7) and the RAN
(ran-protocols.md 12) from src/{core,phy,ran}/CMakeLists.txt of the checked tree, so the build and
this check cannot disagree. Prints file:line: message; exit status 1 on a finding.
"""

import argparse
import os
import re
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
# File types below src/. Any other type is an error: a header the check does not read hides code.
CODE = {".h", ".cpp", ".cu"}
OTHER = {".cmake", ".patch", ".py", ".pyc", ".sql"}
SKIP_IN_ROOT = {"build", "docs", "plan"}

ARCH = ("src/common/arch/",)
SIMD = ("src/common/simd/",)
CUDA_FILE = "src/phy/cuda/cuda_runtime.cu"
MODULE_RULES = {"phy": "phy.md 7", "ran": "ran-protocols.md 12"}

TOKEN = re.compile(
    r"""//[^\n]*|/\*.*?\*/                                  # comments
      |R"(?P<delim>[^()\s\\]*)\(.*?\)(?P=delim)"           # raw strings
      |"(?:\\.|[^"\\\n])*"
      |(?<![0-9a-fA-F])'(?:\\[^'\n]+|\\'|[^'\\\n])'        # not the digit separator
    """,
    re.S | re.X,
)
SPLICE = re.compile(r"(?:[^\n]*\\[ \t]*\n)+[^\n]*")
INCLUDE = re.compile(
    r"^[ \t\f\v]*(?:#|%:)[ \t\f\v]*(include_next|include|import)\b[ \t\f\v]*([^\n]*)", re.M)
HEADER_NAME = re.compile(r'(")([^"\n]+)"|(<)([^>\n]+)>')
# A header of ours may share such a name, as phy/common/limits.h does. An include directory that puts
# it in front of the system's breaks the C++ library, so <limits.h> always is the system's.
C_HEADER = re.compile(
    r"^(?:assert|complex|ctype|errno|fenv|float|inttypes|limits|locale|math|pthread|sched|setjmp"
    r"|signal|stdarg|stddef|stdint|stdio|stdlib|string|time|uchar|unistd|wchar|wctype)\.h$")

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
# Headers that no #include shows. Precompiled ones reach the compiler as -include, too.
FORCED_INCLUDE = re.compile(r"(?<![\w-])--?(?:include|imacros)|\w*(?i:precompile_headers)\b")
CMAKE_COMMENT = re.compile(r'"(?:\\.|[^"\\])*"|#[^\n]*', re.S)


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


def directives(text):
    """The text without comments, where a directive that a comment continues is one line."""
    def join(match):
        return blank(match).replace("\n", "\\\n") if match.group()[0] == "/" else match.group()

    return splice(TOKEN.sub(join, text))


def module(path):
    """The directory below the layer: src/phy/ldpc/cpu/x.h is of ldpc, src/phy/x.cpp of none."""
    parts = path.split("/")
    return parts[2] if len(parts) > 3 else ""


class Checker:
    def __init__(self, root):
        self.root = root
        self.findings = []
        self.files = []

        def sets(layer, prefix):
            file = root / f"src/{layer}/CMakeLists.txt"
            return read_cmake_sets([file] if file.is_file() else [], prefix)

        self.core_callbacks = sets("core", "GSTACK_CORE_CALLBACKS_")
        self.hidden = {"phy": sets("phy", "GSTACK_PHY_HIDDEN_")}
        self.ran_libs = sets("ran", "GSTACK_RAN_LIBS_")
        self.ran_libraries = sets("ran", "GSTACK_RAN_").get("LIBRARIES", [])
        self.module_deps = {"core": sets("core", "GSTACK_CORE_DEPS_"),
                            "phy": sets("phy", "GSTACK_PHY_DEPS_"),
                            "ran": sets("ran", "GSTACK_RAN_DEPS_")}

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

        def in_layer(place):
            parts = place.split("/")
            return len(parts) > 2 and parts[0] == "src" and parts[1] in LAYER_DEPS

        # The lookup of the compiler: next to the file (quotes only), then below src/. If neither
        # exists, every place the name can mean is checked, also behind include directories that a
        # module adds itself.
        below = os.path.normpath(os.path.join("src", name))
        places = [below]
        if quote == '"':
            beside = os.path.normpath(os.path.join(os.path.dirname(path), name))
            places = [beside, below]
        existing = [place for place in places if (self.root / place).is_file()]
        if existing:
            places = existing[:1]
        else:
            if in_layer(below) and not name.startswith("."):
                places = [below]
            if quote == '"' or not C_HEADER.match(name):
                places += self.with_name(name)

        layer = path.split("/")[1]
        allowed = LAYER_DEPS.get(layer, []) + [layer]
        for place in places:
            if not place.startswith("src/") and (self.root / place).is_file():
                report(f"{name}: outside of src/")
                return
            if not in_layer(place):
                continue
            if not any(place.startswith(f"src/{dep}/") for dep in allowed):
                report(f"{name}: src/{layer} may include only {', '.join(sorted(allowed))} (3.5)")
                return
            if not place.endswith(".h"):
                report(f"{name}: only .h files are included (8.1)")
                return
            message = None
            if layer == "core" and place.startswith("src/core/"):
                message = self.core_boundary(path, place)
            elif layer in ("phy", "ran") and place.startswith(f"src/{layer}/"):
                message = self.path_boundary(path, place)
            elif layer == "ran" and place.startswith("src/common/"):
                message = self.library_boundary(path, place)
            if message:
                report(f"{name}: {message}")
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

    def with_name(self, name):
        """The files that an include directory, whatever it is, can make out of the name."""
        tail = "/" + re.sub(r"^(?:\.\./)+", "", os.path.normpath(name))
        return [file for file in self.files
                if f"/{file}".endswith(tail) or tail.endswith(f"/{file}")]

    def path_boundary(self, path, header):
        """The reason why a file of the PHY or the RAN must not include a header of its layer."""
        layer, here = path.split("/")[1], module(path)

        def below(prefixes):
            return any(f"{header}/".startswith(f"src/{layer}/{prefix}/") for prefix in prefixes)

        allowed = [here, *self.module_deps[layer].get(here, [])]
        if not here or (below(allowed) and not below(self.hidden.get(layer, {}).get(here, []))):
            return None
        return f"src/{layer}/{here} must not include it ({MODULE_RULES[layer]})"

    def library_boundary(self, path, header):
        """The reason why a file of the RAN must not include a header of src/common, or None."""
        here, library = module(path), module(header)
        if library not in self.ran_libraries or library in self.ran_libs.get(here, []):
            return None
        return f"src/ran/{here} must not include it ({MODULE_RULES['ran']})"

    def core_boundary(self, path, header):
        """The reason why a file of the core must not include a header of the core, or None."""
        here, there = module(path), module(header)
        if here == "app" or header == "src/core/types.h":
            return None
        public = header == f"src/core/{there}/api.h"
        if path == f"src/core/{here}/api.h" and not public:
            return "api.h may include only core/types.h and other api.h (core-network.md 8.2)"
        if here and there == here:
            return None
        deps = self.module_deps["core"].get(here, [])
        if there == "nas" and "nas" in deps:
            return None
        if public and there in deps + self.core_callbacks.get(here, []):
            return None
        return f"src/core/{here} must not include it (core-network.md 8.2)"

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
        layer = path.split("/")[1]
        if layer not in LAYER_DEPS or path.count("/") < 2:
            self.findings.append(f"{path}:1: not in a directory of platform.md 9")
            return
        name = module(path)
        if layer == "ran" and not name:  # unlike the others it has no files outside of the modules
            name = os.path.basename(path)
        if name and name not in self.module_deps.get(layer, [name]):
            self.findings.append(f"{path}:1: src/{layer}/{name} has no "
                                 f"GSTACK_{layer.upper()}_DEPS_{name} in src/{layer}/CMakeLists.txt")
            return
        if path.endswith(".cu") and path != CUDA_FILE:
            self.findings.append(f"{path}:1: the only .cu file is {CUDA_FILE} (5.1)")
        lines = directives(splice(text))
        for match in INCLUDE.finditer(lines):
            self.check_include(path, lines, match)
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
        cmake = path.endswith((".cmake", "CMakeLists.txt"))
        if cmake:
            text = CMAKE_COMMENT.sub(lambda m: blank(m) if m.group()[0] == "#" else m.group(), text)
        if cmake or path == "CMakePresets.json":
            self.search(path, text, FORCED_INCLUDE, "headers are included with #include only (3.5)")
        if re.fullmatch(r"cmake/arch_\w+\.cmake", path):
            return
        if cmake:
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
            self.files += [os.path.normpath(os.path.join(relative, name))
                           for name in sorted(files + links)]
        for path in self.files:
            self.check_file(path)
        return self.findings


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--root", type=Path, default=REPO, help="default: this repository")
    findings = Checker(parser.parse_args().root.resolve()).run()
    print("\n".join(findings) if findings else "check_arch: ok")
    return 1 if findings else 0


if __name__ == "__main__":
    sys.exit(main())
