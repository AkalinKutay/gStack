// Ubuntu's libbenchmark_main.a holds LTO bytecode of another g++ release and breaks LTO links.
#include <benchmark/benchmark.h>

BENCHMARK_MAIN();
