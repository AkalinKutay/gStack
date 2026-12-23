"""One violation per rule of scripts/dev/check_arch.py, and the allowed counterpart."""

import glob
import os
import re
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

SCRIPT = Path(__file__).resolve().parents[3] / "scripts/dev/check_arch.py"

# file, content, expected part of the finding
VIOLATIONS = [
    ("src/phy/crc/crc.cpp", "#include <immintrin.h>\n", "immintrin.h: only in kernels"),
    ("src/phy/crc/crc_scalar.cpp", "#include <arm_neon.h>\n", "arm_neon.h: only in kernels"),
    ("src/phy/a.h", "__m256i v;\n", "__m256i: only in kernels"),
    ("src/phy/a.cpp", "auto r = _mm256_add_epi8(x, y);\n", "_mm256_add_epi8: only in kernels"),
    ("src/phy/a.cpp", "\n\nint16x8_t v;\n", "a.cpp:3: int16x8_t: only in kernels"),
    ("src/phy/a.cpp", "r = vqaddq_s8(a, b);\n", "vqaddq_s8: only in kernels"),
    ("src/phy/a.cpp", "x = __builtin_ia32_paddb256(a, b);\n", "__builtin_ia32_paddb256: only in kernels"),
    ("src/phy/ldpc/dec_avx2.cpp", "#include <cpuid.h>\n", "cpuid.h: only in src/common/arch"),
    ("src/common/exec/pool.cpp", "auto t = __rdtsc();\n", "__rdtsc: only in src/common/arch"),
    ("src/common/exec/pool.cpp", "_mm_pause();\n", "_mm_pause: only in src/common/arch"),
    ("src/common/exec/pool.cpp", 'asm volatile("nop");\n', "asm: only in src/common/arch"),
    ("src/common/exec/pool.cpp", "#ifdef __x86_64__\n#endif\n", "__x86_64__: only in src/common/arch"),
    ("src/ran/mac/a.cpp", "#if defined(__AVX2__)\n#endif\n", "__AVX2__: only in src/common/arch"),
    ("src/phy/a.cpp", '__attribute__((target("avx2"))) void f();\n', "flags belong to cmake/arch_"),
    ("src/phy/CMakeLists.txt", "target_compile_options(x PRIVATE -mavx2)\n", "-mavx2: flags belong"),
    ("cmake/options.cmake", "add_compile_options(-march=native)\n", "-march=native: flags belong"),
    (".github/workflows/ci.yml", "run: g++ -march=native x.cpp\n", "-march=native: flags belong"),
    ("src/phy/cuda/cuda_l1.cpp", "#include <cuda_runtime.h>\n", "cuda_runtime.h: only in src/phy/cuda"),
    ("src/phy/cuda/cuda_l1.cpp", "cudaGraphLaunch(g, s);\n", "cudaGraphLaunch: only in src/phy/cuda"),
    ("src/phy/cuda/other.cu", "\n", "the only .cu file"),
    ("src/common/buffer/a.h", '#include "phy/api/l1.h"\n', "src/common may include only common"),
    ("src/radio/api/a.h", '#include "phy/api/l1.h"\n', "src/radio may include only common, radio"),
    ("src/phy/a.h", '#include "radio/api/radio.h"\n', "src/phy may include only common, phy"),
    ("src/ran/a.h", '#include "phy/common/limits.h"\n', "src/ran may include only common, phy/api, ran"),
    ("src/core/amf/a.h", '#include "ran/api/l3.h"\n', "src/core may include only common, core"),
    ("src/phy/crc/a.h", '#include "../../ran/api/l2.h"\n', "src/phy may include only common, phy"),
    ("src/gnb/app/a.cpp", '#include "core/amf/api.h"\n', "src/gnb may include only"),
    ("src/core/app/a.cpp", '#include "sim/ue.h"\n', "src/core may include only"),
    ("src/ims/a.h", "\n", "not in a directory of platform.md 9"),
    ("src/gnb/app/a.cpp", '#include "phy/processor/cpu_l1.h"\n',
     "src/gnb may include only common, gnb, phy/api, radio, ran"),
    # File types and places the check would not read.
    ("src/phy/a.inl", "\n", "a.inl:1: unknown file type"),
    ("src/phy/a.ipp", "\n", "unknown file type"),
    ("src/phy/a.tcc", "\n", "unknown file type"),
    ("src/phy/a.cc", "\n", "unknown file type"),
    ("src/phy/a.hh", "\n", "unknown file type"),
    ("src/phy/a.def", "\n", "unknown file type"),
    ("src/phy/a.S", "\n", "unknown file type"),
    ("src/phy/a", "\n", "unknown file type"),
    ("src/phy/build/a.cpp", "__m256i v;\n", "__m256i: only in kernels"),
    ("src/phy/docs/a.cpp", "__m256i v;\n", "__m256i: only in kernels"),
    ("src/phy/.x/a.h", "__m256i v;\n", "__m256i: only in kernels"),
    ("tests/build/CMakeLists.txt", "add_compile_options(-mavx2)\n", "-mavx2: flags belong"),
    # Spellings of #include.
    ("src/phy/a.cpp", '#define X "ran/api/l2.h"\n#include X\n', "a.cpp:2: #include X: only"),
    ("src/phy/a.cpp", '#include_next "phy/api/l1.h"\n', "#include_next"),
    ("src/phy/a.cpp", '#import "phy/api/l1.h"\n', "#import"),
    ("src/phy/a.cpp", '#include "common/../ran/api/l2.h"\n', "src/phy may include only"),
    ("src/phy/a.cpp", "#include <common/../ran/api/l2.h>\n", "src/phy may include only"),
    ("src/phy/a.cpp", "#include <../src/ran/api/l2.h>\n", "src/phy may include only"),
    ("src/phy/a.cpp", '#include "./ran/api/l2.h"\n', "src/phy may include only"),
    ("src/phy/a.cpp", '#include "/opt/ran/api/l2.h"\n', "absolute path"),
    ("src/phy/a.cpp", '# /* x */ include /* y */ "ran/api/l2.h"\n', "src/phy may include only"),
    ("src/phy/a.cpp", '%:include "ran/api/l2.h"\n', "src/phy may include only"),
    ("src/phy/a.cpp", '\n#incl\\\nude \\  \n"ran/api/l2.h"\n', "a.cpp:2: ran/api/l2.h: src/phy"),
    ("src/phy/a.cpp", "int a; \\\n int b;\n__m2\\\n56i v;\n", "a.cpp:3: __m256i: only in kernels"),
    # Spellings of the target attribute.
    ("src/phy/a.cpp", '#pragma GCC target("avx2")\n', "target: flags belong"),
    ("src/phy/a.cpp", '#  pragma GCC \\\n target("avx2")\n', "target: flags belong"),
    ("src/phy/a.cpp", '_Pragma("GCC target(\\"avx2\\")")\n', "target: flags belong"),
    ("src/phy/a.cpp", '_Pragma(R"(GCC target("avx2"))")\n', "target: flags belong"),
    ("src/phy/a.cpp", '#pragma clang attribute push(__attribute__((target("avx2"))), apply_to=any)\n',
     "target: flags belong"),
    ("src/phy/a.cpp", '__attribute__((noinline, target("avx2"))) void f();\n', "target: flags"),
    ("src/phy/a.cpp", "__attribute__((aligned(alignof(int)), __target__(X))) void f();\n",
     "target: flags belong"),
    ("src/phy/a.cpp", '[[gnu::noinline, gnu::target("avx2")]] void f();\n', "target: flags"),
    ("src/phy/a.cpp", "[[using gnu: noinline, target(X)]] void f();\n", "target: flags belong"),
    ("src/phy/a.cpp", "[[__gnu__::__target__(X)]] void f();\n", "target: flags belong"),
    ("src/phy/a.cpp", '[[gnu::target_clones("avx2", "default")]] void f();\n', "target: flags"),
    ("src/phy/a.cpp", '#define FAST target("avx2")\n', "target: flags belong"),
]

# Names of every family of arm_neon.h that are easy to lose from the pattern.
NEON_CALLS = """vaddq_s16 vabdl_u8 vld2q_f32 vld1q_u8_x4 vst1q_s8 vaeseq_u8 vaesmcq_u8 vmull_p64
vreinterpretq_u64_p128 vgetq_lane_u64 vshrn_n_u16 vcombine_s8 vqtbl4q_u8 vqmovn_high_s32 vfmaq_f32
vrshrq_n_s32 veorq_u8 vbslq_s8 vzip1q_u8 vdupq_n_u8 vcvtq_f32_s32 vpaddq_f32 vextq_u8 vtrn1q_s16
vrev64q_u8 vuzp2q_u8 vmaxvq_u8 vceqq_u8 vandq_u8 vsraq_n_u8 vsetq_lane_u8 vsha256hq_u32""".split()
OUR_CALLS = "value_u8 varint_u32 vec_s16 version_u32 view_u8 valid_u16 volume_f32 vlan_u16 vci_u8".split()
ARM_HEADERS = glob.glob("/usr/lib/gcc*/aarch64-linux-gnu/*/include/arm_neon.h")

ALLOWED = [
    ("src/common/arch/x86_64/a.h", "#include <cpuid.h>\n#include <immintrin.h>\n#ifdef __x86_64__\n#endif\n"
                                   "inline void f() { _mm_pause(); __asm__(\"nop\"); }\n"),
    ("src/common/simd/avx2.h", "#include <immintrin.h>\n__m256 f(__m256 a);\n"),
    ("src/phy/ldpc/cpu/dec_avx2.cpp", "#include <immintrin.h>\n__m256i v = _mm256_setzero_si256();\n"),
    ("src/phy/crc/crc_armce.cpp", "#include <arm_neon.h>\nauto p = vmull_p64(a, b);\n"),
    ("src/phy/cuda/cuda_runtime.cu", "#include <cuda_runtime.h>\nvoid f() { cudaGraphLaunch(g, s); }\n"),
    ("src/phy/l1_factory.cpp", '#include "phy/cuda/cuda_l1.h"\n#include "common/types.h"\n'),
    ("src/ran/api/l2.h", '#include "phy/api/l1.h"\n#include "common/result.h"\n#include <uhd/version.h>\n'),
    ("src/gnb/app/a.cpp", '#include "ran/mac/mac.h"\n#include "radio/api/radio.h"\n'
                          '#include "phy/api/l1.h"\n'),
    ("src/phy/crc/b.cpp", '#include "crc.h"\n#include "../api/l1.h"\n#include "common/./types.h"\n'
                          "[[nodiscard]] int target(int); int t = target(1); auto x = a[[] { return 0; }()];\n"
                          "__attribute__((noinline)) void f(int target);\n"),
    ("src/core/udm/schema.sql", "\n"),
    ("src/common/asn1/generate.py", "\n"),
    ("src/phy/a.cpp", "// _mm256_add_epi8, asm, __x86_64__, cudaMalloc\n/* __m256i */\n"
                      "const char* s = \"asm __rdtsc() vqaddq_s8(a)\"; int n = 1'000'000; int value_u8 = 'a';\n"),
    ("cmake/arch_x86_64.cmake", "set(X -march=x86-64-v3 -mavxvnni)\n"),
    ("cmake/kernels.cmake", "# see -mavx2\nset(Y a-march b-m32 -max_total_time=60)\n"),
    ("scripts/host/rt.sh", "mkdir -m 755 x\n"),
    ("build/dev/x.cmake", "set(X -march=native)\n"),
]


def check(files, links=()):
    with tempfile.TemporaryDirectory() as root:
        for name, content in files:
            path = Path(root) / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(content, encoding="utf-8")
        for name, target in links:
            os.symlink(target, Path(root) / name)
        run = subprocess.run([sys.executable, SCRIPT, "--root", root], capture_output=True, text=True)
        return run.returncode, run.stdout + run.stderr


class CheckArch(unittest.TestCase):
    def test_every_violation_is_found(self):
        for name, content, expected in VIOLATIONS:
            with self.subTest(file=name, content=content):
                status, output = check([(name, content)])
                self.assertEqual(status, 1, output)
                self.assertIn(expected, output)
                self.assertEqual(len(output.splitlines()), 1, output)

    def test_neon_names(self):
        for name in NEON_CALLS:
            self.assertIn(f"{name}: only in kernels", check([("src/phy/a.cpp", f"{name}(x);\n")])[1])
        calls = "".join(f"{name}(x);\n" for name in OUR_CALLS)
        self.assertEqual(check([("src/phy/a.cpp", calls)])[1], "check_arch: ok\n")

    @unittest.skipUnless(ARM_HEADERS, "no aarch64 compiler")
    def test_every_neon_intrinsic(self):
        text = Path(ARM_HEADERS[0]).read_text(encoding="utf-8")
        names = sorted(set(re.findall(r"^(v[a-z0-9]+(?:_[a-z0-9]+)*) \(", text, re.M)))
        self.assertGreater(len(names), 3000)
        output = check([("src/phy/a.cpp", "".join(f"{name}(x);\n" for name in names))])[1]
        self.assertEqual(len(output.splitlines()), len(names))

    def test_existing_file_decides(self):
        # Next to the including file first: this is src/phy/ran/a.h, not src/ran/a.h.
        files = [("src/phy/ran/a.h", "\n"), ("src/phy/b.cpp", '#include "ran/a.h"\n')]
        self.assertEqual(check(files)[1], "check_arch: ok\n")
        outside = [("tests/x.h", "\n"), ("src/phy/b.cpp", '#include "../../tests/x.h"\n')]
        self.assertIn("outside of src/", check(outside)[1])

    def test_symbolic_links(self):
        files = [("src/ran/api/l2.h", "\n"), ("src/phy/b.cpp", "\n")]
        for link in (("src/phy/l2.h", "../ran/api/l2.h"), ("src/phy/ran", "../ran")):
            self.assertIn(f"{link[0]}:1: symbolic link", check(files, [link])[1])

    def test_allowed_places_pass(self):
        status, output = check(ALLOWED)
        self.assertEqual((status, output), (0, "check_arch: ok\n"))


if __name__ == "__main__":
    unittest.main()
