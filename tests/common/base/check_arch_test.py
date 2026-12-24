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
    ("src/ran/mac/a.h", '#include "phy/common/limits.h"\n', "src/ran may include only common, phy/api, ran"),
    ("src/core/amf/a.h", '#include "ran/api/l3.h"\n', "src/core may include only common, core"),
    ("src/phy/crc/a.h", '#include "../../ran/api/l2.h"\n', "src/phy may include only common, phy"),
    ("src/gnb/app/a.cpp", '#include "core/amf/api.h"\n', "src/gnb may include only"),
    ("src/core/app/a.cpp", '#include "sim/ue.h"\n', "src/core may include only"),
    ("src/ims/a.h", "\n", "not in a directory of platform.md 9"),
    ("src/gnb/app/a.cpp", '#include "phy/processor/cpu_l1.h"\n',
     "src/gnb may include only common, gnb, phy/api, radio, ran"),
    # Headers that no #include shows.
    ("src/phy/crc/CMakeLists.txt", "target_compile_options(x PRIVATE -include ${y}/ran/api/l2.h)\n",
     "-include: headers are included with #include only"),
    ("src/phy/CMakeLists.txt", 'set(CMAKE_CXX_FLAGS "-O2 # -Wp,-imacros,x.h")\n', "-imacros: headers"),
    ("cmake/arch_x86_64.cmake", "add_compile_options(SHELL:--include=x.h)\n", "--include: headers"),
    ("tests/phy/CMakeLists.txt", "target_precompile_headers(gstack_phy PRIVATE x.h)\n",
     "target_precompile_headers: headers"),
    ("CMakePresets.json", '{"CMAKE_CXX_FLAGS": "-include x.h"}\n', "-include: headers"),
    # File types and places the check would not read.
    ("src/phy/a.inl", "\n", "a.inl:1: unknown file type"),
    ("src/phy/a.ipp", "\n", "unknown file type"),
    ("src/phy/a.tcc", "\n", "unknown file type"),
    ("src/phy/a.cc", "\n", "unknown file type"),
    ("src/phy/a.hh", "\n", "unknown file type"),
    ("src/phy/a.def", "\n", "unknown file type"),
    ("src/phy/a.S", "\n", "unknown file type"),
    ("src/phy/a", "\n", "unknown file type"),
    ("src/phy/crc/build/a.cpp", "__m256i v;\n", "__m256i: only in kernels"),
    ("src/phy/crc/docs/a.cpp", "__m256i v;\n", "__m256i: only in kernels"),
    ("src/phy/crc/.x/a.h", "__m256i v;\n", "__m256i: only in kernels"),
    ("tests/build/CMakeLists.txt", "add_compile_options(-mavx2)\n", "-mavx2: flags belong"),
    # Included files the check would not read as headers.
    ("src/phy/a.cpp", '#include "phy/x/body.sql"\n', "only .h files are included"),
    ("src/phy/a.cpp", "#include <phy/x/body.py>\n", "only .h files are included"),
    ("src/phy/a.cpp", '#include "b.cpp"\n', "only .h files are included"),
    ("src/ran/mac/a.cpp", '#include "common/x"\n', "only .h files are included"),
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
    ("src/phy/a.cpp", '\n/* x\n*/ # /*\n\n*/ include /*\n*/ "ran/api/l2.h"\n', "a.cpp:2: ran/api/l2.h: src/phy"),
    ("src/phy/a.cpp", '\f# include\v"ran/api/l2.h"\n', "src/phy may include only"),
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

# The lists of src/core/CMakeLists.txt in the trees below; the real ones belong to the core.
CORE_LISTS = """set(GSTACK_CORE_DEPS_nas "")
set(GSTACK_CORE_DEPS_security "")
set(GSTACK_CORE_DEPS_udm security)
set(GSTACK_CORE_DEPS_smf udm
    nas)
set(GSTACK_CORE_DEPS_amf smf udm)
set(GSTACK_CORE_DEPS_app nas security udm smf amf)
set(GSTACK_CORE_CALLBACKS_smf amf)
"""

# file, #include operand, expected part of the finding; None: allowed
CORE_INCLUDES = [
    ("smf/a.cpp", '"core/types.h"', None),
    ("smf/a.cpp", '"core/smf/x/y.h"', None),
    ("smf/a.cpp", '"x/y.h"', None),
    ("smf/a.cpp", '"core/udm/api.h"', None),
    ("smf/a.cpp", '"core/nas/codec/ie.h"', None),
    ("smf/a.cpp", '"core/amf/api.h"', None),  # callback
    ("smf/a.cpp", '"common/result.h"', None),
    ("smf/api.h", '"core/types.h"', None),
    ("smf/api.h", '"core/udm/api.h"', None),
    ("app/main.cpp", '"core/udm/store/store.h"', None),
    ("app/main.cpp", '"core/amf/api.h"', None),
    ("smf/a.cpp", '"core/udm/store/store.h"', "src/core/smf must not include it"),
    ("smf/a.cpp", '"core/amf/gmm.h"', "src/core/smf must not include it"),
    ("smf/x/a.cpp", '"../../udm/store.h"', "src/core/smf must not include it"),
    ("smf/x/a.cpp", "<core/smf/../udm/store.h>", "src/core/smf must not include it"),
    ("smf/a.cpp", '"core/security/api.h"', "src/core/smf must not include it"),
    ("udm/a.cpp", '"core/smf/api.h"', "src/core/udm must not include it"),
    ("amf/a.cpp", '"core/nas/codec.h"', "src/core/amf must not include it"),
    ("smf/api.h", '"core/smf/x.h"', "api.h may include only core/types.h and other api.h"),
    ("smf/api.h", '"x.h"', "api.h may include only core/types.h and other api.h"),
    ("smf/api.h", '"core/nas/codec.h"', "api.h may include only core/types.h and other api.h"),
    ("smf/api.h", '"core/security/api.h"', "src/core/smf must not include it"),
    ("types.h", '"core/udm/api.h"', "must not include it"),
    ("billing/a.cpp", "<vector>", "src/core/billing has no GSTACK_CORE_DEPS_billing"),
]

# As src/ran/CMakeLists.txt.
RAN_LISTS = """set(GSTACK_RAN_DEPS_api "")
set(GSTACK_RAN_DEPS_mac api)
set(GSTACK_RAN_DEPS_rrc api mac/pdu/pdu.h)
set(GSTACK_RAN_LIBS_mac "")
set(GSTACK_RAN_LIBS_rrc asn1
    crypto)
set(GSTACK_RAN_MODULES api mac rrc)
set(GSTACK_RAN_LIBRARIES asn1 crypto sctp)
"""

# file, #include operand, whether it is allowed
RAN_INCLUDES = [
    ("mac/a.cpp", '"ran/api/l2.h"', True),
    ("mac/a.cpp", '"ran/mac/pdu/x.h"', True),
    ("mac/pdu/a.cpp", '"../x.h"', True),
    ("mac/a.cpp", '"phy/api/l1.h"', True),
    ("mac/a.cpp", '"common/buffer/pool.h"', True),  # gstack_common
    ("mac/a.cpp", '"common/types.h"', True),
    ("rrc/a.cpp", '"common/asn1/asn1.h"', True),
    ("rrc/a.cpp", "<common/crypto/kdf/kdf.h>", True),
    ("rrc/a.cpp", '"ran/mac/pdu/pdu.h"', True),
    ("rrc/a.cpp", '"ran/mac/pdu/x.h"', False),
    ("mac/a.cpp", '"ran/rrc/x.h"', False),
    ("mac/pdu/a.cpp", '"../../rrc/x.h"', False),
    ("api/a.h", '"ran/mac/x.h"', False),
    ("mac/a.cpp", '"ran/x.h"', False),
    ("mac/a.cpp", '"common/asn1/asn1.h"', False),
    ("rrc/a.cpp", '"common/sctp/sctp.h"', False),
    ("api/a.h", "<common/../common/crypto/cipher.h>", False),
]

# As src/phy/CMakeLists.txt.
PHY_LISTS = """set(GSTACK_PHY_DEPS_api "")
set(GSTACK_PHY_DEPS_common "")
set(GSTACK_PHY_DEPS_crc common)
set(GSTACK_PHY_DEPS_ldpc common crc)
set(GSTACK_PHY_DEPS_uplink api common
    crc ldpc)
set(GSTACK_PHY_DEPS_cuda api ldpc/row_set.h ldpc/tables)
set(GSTACK_PHY_HIDDEN_uplink ldpc/cpu)
"""

# file, #include operand, whether it is allowed
PHY_INCLUDES = [
    ("l1_factory.cpp", '"phy/ldpc/cpu/dec.h"', True),
    ("ldpc/cpu/dec.cpp", '"phy/ldpc/cpu/dec.h"', True),
    ("ldpc/cpu/dec.cpp", '"../decoder.h"', True),
    ("ldpc/a.cpp", '"phy/crc/crc.h"', True),
    ("ldpc/a.cpp", "<phy/common/limits.h>", True),
    ("ldpc/a.cpp", '"common/types.h"', True),
    ("uplink/a.cpp", '"phy/ldpc/decoder.h"', True),
    ("cuda/a.cpp", '"phy/ldpc/row_set.h"', True),
    ("cuda/a.cpp", '"phy/ldpc/tables/bg1.h"', True),
    ("ldpc/a.cpp", '"phy/uplink/pusch.h"', False),
    ("ldpc/a.cpp", '"phy/l1_factory.h"', False),
    ("ldpc/a.cpp", "<phy/ldpc/../api/l1.h>", False),
    ("ldpc/cpu/dec.cpp", '"../../api/l1.h"', False),
    ("common/a.h", '"phy/crc/crc.h"', False),
    ("api/l1.h", '"phy/common/limits.h"', False),
    ("uplink/a.cpp", '"phy/ldpc/cpu/dec.h"', False),
    ("uplink/a.cpp", '"../ldpc/cpu/dec.h"', False),
    ("cuda/a.cpp", '"phy/ldpc/tables2/bg1.h"', False),
    ("cuda/a.cpp", '"phy/ldpc/decoder.h"', False),
]

# What may stand in front of, or in, a forbidden include of phy/api/l1.h, and its line.
PHY_SPELLINGS = [
    ('#include "phy/common/limits.h"  // [0, n)\n#include "phy/api/l1.h"\n', 2),
    ('// a;b ] "\n#include "phy/api/l1.h"\n', 2),
    ('#/* [ */include/* ; */"phy/api/l1.h"\n', 1),
    ('\n# /*\n*/ include /*\n*/ "phy/api/l1.h"\n', 2),
    ('/* x\n*/ #include "phy/api/l1.h"\n', 1),
    ('#inc\\\nlude \\\n"phy/api/\\\nl1.h"\n', 1),
    ('/\\\n/ /*\n#include "phy/api/l1.h"\n// */\n', 3),
    ('%:include "phy/api/l1.h"\n', 1),
    ('%\\\n: include <phy/api/l1.h>\n', 1),
]

# Names that only an include directory of the module resolves, for a file of uplink.
PHY_HEADERS = [(f"src/phy/{name}", "\n") for name in (
    "ldpc/cpu/dec.h", "ldpc/decoder.h", "processor/queues.h", "processor/time.h", "uplink/x/pusch.h")]
PHY_INCLUDE_DIRECTORIES = [
    ('"cpu/dec.h"', "src/phy/uplink must not include it"),
    ('"dec.h"', "src/phy/uplink must not include it"),
    ("<dec.h>", "src/phy/uplink must not include it"),
    ("<ldpc/cpu/dec.h>", "src/phy/uplink must not include it"),
    ("<../cpu/dec.h>", "src/phy/uplink must not include it"),
    ("<src/phy/ldpc/cpu/dec.h>", "src/phy/uplink must not include it"),
    ("<repository/src/phy/ldpc/cpu/dec.h>", "src/phy/uplink must not include it"),
    ('"queues.h"', "src/phy/uplink must not include it"),
    ('"l2.h"', "src/phy may include only common, phy"),
    ('"tests/phy/support.h"', "outside of src/"),
    ("<support.h>", "outside of src/"),
    ("<table.inc>", "outside of src/"),
    ('"body.sql"', "only .h files are included"),
    ('"common/l3.h"', "src/phy may include only common, phy"),
    ('"decoder.h"', None),
    ('"pusch.h"', None),
    ('"time.h"', "src/phy/uplink must not include it"),
    ("<time.h>", None),
    ("<uhd/decoder.h>", None),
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
    ("src/phy/crc/b.cpp", '#include "crc.h"\n#include "../common/limits.h"\n#include "common/./types.h"\n'
                          "[[nodiscard]] int target(int); int t = target(1); auto x = a[[] { return 0; }()];\n"
                          "__attribute__((noinline)) void f(int target);\n"),
    ("src/core/udm/schema.sql", "\n"),
    ("src/common/asn1/generate.py", "\n"),
    ("src/common/asn1/asn1c.patch", "\n"),
    ("src/phy/a.cpp", "// _mm256_add_epi8, asm, __x86_64__, cudaMalloc\n/* __m256i */\n"
                      "const char* s = \"asm __rdtsc() vqaddq_s8(a)\"; int n = 1'000'000; int value_u8 = 'a';\n"),
    ("cmake/arch_x86_64.cmake", "set(X -march=x86-64-v3 -mavxvnni)\n"),
    ("cmake/kernels.cmake", "# see -mavx2, -include\nset(Y a-march b-m32 -max_total_time=60)\n"
                            "target_include_directories(x SYSTEM PUBLIC ${out}/include)\n"),
    ("scripts/host/rt.sh", "mkdir -m 755 x\n"),
    ("build/dev/x.cmake", "set(X -march=native)\n"),
]


def check(files, links=()):
    files = [("src/core/CMakeLists.txt", CORE_LISTS), ("src/phy/CMakeLists.txt", PHY_LISTS),
             ("src/ran/CMakeLists.txt", RAN_LISTS), *files]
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
        # Next to the including file first: this is src/phy/crc/ran/a.h, not src/ran/a.h.
        files = [("src/phy/crc/ran/a.h", "\n"), ("src/phy/crc/b.cpp", '#include "ran/a.h"\n')]
        self.assertEqual(check(files)[1], "check_arch: ok\n")
        outside = [("tests/x.h", "\n"), ("src/phy/b.cpp", '#include "../../tests/x.h"\n')]
        self.assertIn("outside of src/", check(outside)[1])

    def test_core_modules(self):
        for name, operand, expected in CORE_INCLUDES:
            with self.subTest(file=name, include=operand):
                status, output = check([(f"src/core/{name}", f"#include {operand}\n")])
                if expected is None:
                    self.assertEqual((status, output), (0, "check_arch: ok\n"))
                else:
                    self.assertIn(expected, output)
                    self.assertEqual(len(output.splitlines()), 1, output)

    def test_lists_of_the_core_are_read(self):
        file = SCRIPT.parents[2] / "src/core/CMakeLists.txt"
        if file.is_file():
            text = file.read_text(encoding="utf-8")
            for module in ("nas", "security", "udm", "ausf", "smf", "amf", "pcf", "upf", "dia", "app"):
                self.assertRegex(text, rf"(?m)^set\(GSTACK_CORE_DEPS_{module} ")
            output = check([("src/core/CMakeLists.txt", text),
                            ("src/core/amf/a.cpp", '#include "core/ausf/api.h"\n'),
                            ("src/core/pcf/a.cpp", '#include "core/amf/api.h"\n')])[1]
            self.assertEqual(output.splitlines(), ["src/core/pcf/a.cpp:1: core/amf/api.h: "
                             "src/core/pcf must not include it (core-network.md 8.2)"])

    def test_phy_modules(self):
        for name, operand, allowed in PHY_INCLUDES:
            with self.subTest(file=name, include=operand):
                output = check([(f"src/phy/{name}", f"#include {operand}\n")])[1]
                expected = (f"src/phy/{name}:1: {operand[1:-1]}: src/phy/{name.split('/')[0]} "
                            "must not include it (phy.md 7)")
                self.assertEqual(output, f"{'check_arch: ok' if allowed else expected}\n")
        output = check([("src/phy/sidelink/a.cpp", '#include "phy/api/l1.h"\n')])[1]
        self.assertEqual(output, "src/phy/sidelink/a.cpp:1: src/phy/sidelink has no "
                                 "GSTACK_PHY_DEPS_sidelink in src/phy/CMakeLists.txt\n")

    def test_ran_modules(self):
        for name, operand, allowed in RAN_INCLUDES:
            with self.subTest(file=name, include=operand):
                output = check([(f"src/ran/{name}", f"#include {operand}\n")])[1]
                expected = (f"src/ran/{name}:1: {operand[1:-1]}: src/ran/{name.split('/')[0]} "
                            "must not include it (ran-protocols.md 12)")
                self.assertEqual(output, f"{'check_arch: ok' if allowed else expected}\n")
        for file, missing in (("src/ran/sdap/a.cpp", "sdap"), ("src/ran/a.cpp", "a.cpp")):
            self.assertEqual(check([(file, "\n")])[1], f"{file}:1: src/ran/{missing} has no "
                             f"GSTACK_RAN_DEPS_{missing} in src/ran/CMakeLists.txt\n")
        # The rules of the spellings and of include directories are the same for every layer.
        files = [("src/ran/rrc/x/y.h", "\n"), ("src/ran/mac/a.cpp", '# /*\n*/ include "y.h"\n')]
        self.assertIn("src/ran/mac must not include it", check(files)[1])

    def test_lists_of_the_ran_are_read(self):
        file = SCRIPT.parents[2] / "src/ran/CMakeLists.txt"
        if file.is_file():
            text = file.read_text(encoding="utf-8")
            for name in ("api", "mac", "rlc", "pdcp", "sdap", "gtpu", "up", "rrc", "ngap"):
                self.assertRegex(text, rf"(?m)^set\(GSTACK_RAN_DEPS_{name} ")
            output = check([("src/ran/CMakeLists.txt", text),
                            ("src/ran/pdcp/a.cpp", '#include "common/crypto/cipher.h"\n'
                                                   '#include "common/asn1/asn1.h"\n'),
                            ("src/ran/rlc/a.cpp", '#include "ran/pdcp/pdcp.h"\n')])[1]
            self.assertEqual(output.splitlines(), [
                "src/ran/pdcp/a.cpp:2: common/asn1/asn1.h: "
                "src/ran/pdcp must not include it (ran-protocols.md 12)",
                "src/ran/rlc/a.cpp:1: ran/pdcp/pdcp.h: "
                "src/ran/rlc must not include it (ran-protocols.md 12)"])

    def test_no_spelling_hides_an_include_of_the_phy(self):
        for text, line in PHY_SPELLINGS:
            with self.subTest(text=text):
                self.assertEqual(check([("src/phy/crc/a.cpp", text)])[1], f"src/phy/crc/a.cpp:{line}: "
                                 "phy/api/l1.h: src/phy/crc must not include it (phy.md 7)\n")

    def test_include_directories_of_a_module_hide_nothing(self):
        others = [("src/ran/api/l2.h", "\n"), ("src/core/nas/common/l3.h", "\n"),
                  ("tests/phy/support.h", "\n"), ("scripts/table.inc", "\n"),
                  ("src/phy/uplink/x/body.sql", "\n"),
                  ("src/phy/CMakeLists.txt", PHY_LISTS + 'set(GSTACK_PHY_DEPS_processor "")\n')]
        for operand, expected in PHY_INCLUDE_DIRECTORIES:
            with self.subTest(include=operand):
                output = check([*others, *PHY_HEADERS, ("src/phy/uplink/a.cpp", f"#include {operand}\n")])[1]
                self.assertIn(expected or "check_arch: ok", output)
                self.assertEqual(len(output.splitlines()), 1, output)

    def test_lists_of_the_phy_are_read(self):
        file = SCRIPT.parents[2] / "src/phy/CMakeLists.txt"
        if file.is_file():
            text = file.read_text(encoding="utf-8")
            for name in ("api", "common", "sequences", "crc", "modulation", "ofdm", "ldpc", "polar",
                         "downlink", "uplink", "processor", "cuda"):
                self.assertRegex(text, rf"(?m)^set\(GSTACK_PHY_DEPS_{name} ")
            output = check([("src/phy/CMakeLists.txt", text),
                            ("src/phy/uplink/a.cpp", '#include "phy/ldpc/decoder.h"\n'
                                                     '#include "phy/ldpc/cpu/dec.h"\n'),
                            ("src/phy/cuda/a.cpp", '#include "phy/polar/tables/reliability.h"\n'
                                                   '#include "phy/polar/encoder.h"\n')])[1]
            self.assertEqual(output.splitlines(), [
                "src/phy/cuda/a.cpp:2: phy/polar/encoder.h: "
                "src/phy/cuda must not include it (phy.md 7)",
                "src/phy/uplink/a.cpp:2: phy/ldpc/cpu/dec.h: "
                "src/phy/uplink must not include it (phy.md 7)"])

    def test_symbolic_links(self):
        files = [("src/ran/api/l2.h", "\n"), ("src/phy/b.cpp", "\n")]
        for link in (("src/phy/l2.h", "../ran/api/l2.h"), ("src/phy/ran", "../ran")):
            self.assertIn(f"{link[0]}:1: symbolic link", check(files, [link])[1])

    def test_allowed_places_pass(self):
        status, output = check(ALLOWED)
        self.assertEqual((status, output), (0, "check_arch: ok\n"))


if __name__ == "__main__":
    unittest.main()
