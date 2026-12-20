#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint32_t nodes;
    uint32_t depth;
    int32_t score;
    char move[8];
} BenchRustResult;

uint32_t bench_rust_prepare(const char* fen, const char* quiet_uci, uint32_t tt_entries);
uint32_t bench_rust_search(uint32_t node_cap, uint32_t time_ms, uint32_t depth_cap, BenchRustResult* out);
uint32_t bench_rust_kernel(uint32_t mode, uint32_t reps, uint32_t* digest);
uint32_t bench_rust_tables_bytes(void);
uint32_t bench_rust_tt_entry_bytes(void);
uint32_t bench_rust_scalar(void);
uint32_t bench_rust_simd_check(void);
int32_t bench_rust_row_dot(int16_t* lanes, const int8_t* remove, const int8_t* add, const int8_t* weight);

// Provided by the common task, identical clock and cooperation policy for both engines.
uint64_t bench_now_us(void);
void bench_cooperate(void);

#ifdef __cplusplus
}
#endif
