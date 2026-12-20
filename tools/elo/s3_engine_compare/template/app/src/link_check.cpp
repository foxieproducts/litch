#include "bench.hpp"
#ifdef BENCH_DRIVER_LINK_CHECK
// Cross-link check while waiting for the original archive. Refuses every real operation.
extern "C" uint32_t bench_rust_prepare(const char*, const char*, uint32_t) { return 0; }
extern "C" uint32_t bench_rust_kernel(uint32_t, uint32_t, uint32_t*) { return 0; }
extern "C" uint32_t bench_rust_search(uint32_t, uint32_t, uint32_t, BenchResult*) { return 0; }
extern "C" uint32_t bench_rust_tables_bytes() { return 0; }
extern "C" uint32_t bench_rust_tt_entry_bytes() { return 0; }
extern "C" uint32_t bench_rust_simd_check() { return 0; }
extern "C" uint32_t bench_rust_scalar() { return 0; }
extern "C" int32_t bench_rust_row_dot(int16_t*, const int8_t*, const int8_t*, const int8_t*) { return INT32_MIN; }
#endif
