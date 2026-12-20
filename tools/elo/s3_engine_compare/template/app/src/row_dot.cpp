#include "bench.hpp"
extern "C" __attribute__((noinline)) int32_t bench_cpp_row_dot(
    int16_t* lanes, const int8_t* remove, const int8_t* add, const int8_t* weight) {
    int32_t sum = 0;
    for (unsigned i = 0; i < 128; ++i) {
        const int32_t value = int32_t(lanes[i]) - remove[i] + add[i];
        lanes[i] = static_cast<int16_t>(value);
        const int32_t t = value < 0 ? 0 : (value > 127 ? 127 : value);
        sum += t * t * weight[i];
    }
    return sum;
}
