#pragma once
#include <stdint.h>
#include "bench_rust.h"

using BenchResult = BenchRustResult;
static_assert(sizeof(BenchResult) == 20);

extern "C" {
int32_t bench_cpp_row_dot(int16_t* lanes, const int8_t* remove, const int8_t* add, const int8_t* weight);
}

namespace bench {
constexpr unsigned WORKER_CORE = 0U;
constexpr unsigned WORKER_STACK = 64U * 1024U;
constexpr unsigned TT_SLOTS = 320;
enum class Arm { RustScalar, RustPie, CppRawScalar, CppRawPie, CppProductScalar, CppProductPie };
enum class Work { Refresh, Forward, Update, Nodes, Millis, Depth, Row, SearchForward };
struct Job {
    Arm arm{};
    Work work{};
    unsigned caseId = 1;
    uint32_t limit = 0;
    unsigned tt = TT_SLOTS;
};
struct Metrics {
    uint64_t us;
    uint64_t cycles;
    uint32_t sampledStack;
};
const char* Name(Arm arm);
const char* Name(Work work);
void StartClock();
Metrics EndClock();
bool Run(const Job& job);
bool EnableRustPie();
bool RustPieEnabled();
uint32_t CppWorkspaceBytes();
}
