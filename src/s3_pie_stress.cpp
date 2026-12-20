// Development-only CP3 ownership test for the production FreeRTOS image.
#include "s3_pie_stress.hpp"

#if defined(LITCH_S3_PIE_STRESS) && LITCH_S3_PIE_STRESS
#if !defined(LITCH_ESP32S3) || !defined(LITCH_MAX_ENABLE_S3_PIE) || !LITCH_MAX_ENABLE_S3_PIE
#error "Select the S3 PIE candidate for the preemption fixture"
#endif
#include <litch_max/classic_chess_acceleration.hpp>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <algorithm>
#include <atomic>
#include <cstdint>

namespace modules::s3_pie_stress {
namespace {

using litch_max::classic_chess::PieStatus;
enum class Result : unsigned { Idle, Running, Passed, NoMemory, TimedOut, Mismatch };
constexpr unsigned kCore = 0;
constexpr unsigned kRounds = 64;
std::atomic<Result> result{Result::Idle};
std::atomic<unsigned> request{0}, acknowledged{0}, completed{0};
static_assert(std::atomic<unsigned>::is_always_lock_free);

// This higher-priority task wakes on a tick while the other task holds its
// pattern in CP3. It forces an ownership change. No CPENABLE manipulation.
void Peer(void*) {
    for (;;) {
        vTaskDelay(1);
        const unsigned round = request.load(std::memory_order_acquire);
        if (round == acknowledged.load(std::memory_order_relaxed)) continue;
        asm volatile("ee.zero.q q0\n ee.zero.q q1\n ee.zero.q q2\n ee.zero.q q3\n"
                     "ee.zero.q q4\n ee.zero.q q5\n ee.zero.q q6\n ee.zero.q q7\n"
                     "ee.zero.accx" ::: "memory");
        acknowledged.store(round, std::memory_order_release);
    }
}

inline uint32_t Cycles() {
    uint32_t cycles;
    asm volatile("rsr.ccount %0" : "=a"(cycles));
    return cycles;
}

__attribute__((noinline)) Result CheckRound(unsigned round) {
    alignas(16) uint32_t expected[32], observed[32];
    for (unsigned i = 0; i < 32; ++i) expected[i] = 0xa501002dU * (i + round);
    const uint32_t low = 0x12345600U | round;
    const uint32_t high = 0x25U;
    asm volatile("ld.qr q0, %[in], 0\n ld.qr q1, %[in], 16\n"
                 "ld.qr q2, %[in], 32\n ld.qr q3, %[in], 48\n"
                 "ld.qr q4, %[in], 64\n ld.qr q5, %[in], 80\n"
                 "ld.qr q6, %[in], 96\n ld.qr q7, %[in], 112\n"
                 "wur.accx_0 %[low]\n wur.accx_1 %[high]"
                 :: [in] "a"(expected), [low] "a"(low), [high] "a"(high) : "memory");
    // No calls or voluntary context switches with live caller-saved q/ACCX.
    request.store(round, std::memory_order_release);
    const auto begin = Cycles();
    while (acknowledged.load(std::memory_order_acquire) != round) {
        if (Cycles() - begin >= 24000000U) return Result::TimedOut;
    }
    uint32_t actualLow, actualHigh;
    asm volatile("st.qr q0, %[out], 0\n st.qr q1, %[out], 16\n"
                 "st.qr q2, %[out], 32\n st.qr q3, %[out], 48\n"
                 "st.qr q4, %[out], 64\n st.qr q5, %[out], 80\n"
                 "st.qr q6, %[out], 96\n st.qr q7, %[out], 112\n"
                 "rur.accx_0 %[low]\n rur.accx_1 %[high]"
                 : [low] "=a"(actualLow), [high] "=a"(actualHigh)
                 : [out] "a"(observed) : "memory");
    return low == actualLow && high == actualHigh && std::equal(expected, expected + 32, observed)
        ? Result::Passed : Result::Mismatch;
}

void Run(void*) {
    TaskHandle_t peer = nullptr;
    Result outcome = Result::NoMemory;
    if (xTaskCreatePinnedToCore(Peer, "pie_peer", 3072, nullptr, 3, &peer, kCore) == pdPASS) {
        for (unsigned round = 1; round <= kRounds; ++round) {
            outcome = CheckRound(round);
            if (outcome != Result::Passed) break;
            completed.store(round, std::memory_order_relaxed);
            vTaskDelay(1);
        }
        vTaskDelete(peer); // Both tasks are pinned to this core.
    }
    if (outcome == Result::Mismatch) litch_max::classic_chess::DisableNnuePie(kCore);
    result.store(outcome, std::memory_order_release);
    vTaskDelete(nullptr);
}

} // namespace

bool Start() {
    if (litch_max::classic_chess::NnuePieStatus(kCore) != PieStatus::Ready ||
        result.exchange(Result::Running, std::memory_order_acq_rel) == Result::Running) return false;
    request.store(0, std::memory_order_relaxed);
    acknowledged.store(0, std::memory_order_relaxed);
    completed.store(0, std::memory_order_relaxed);
    if (xTaskCreatePinnedToCore(Run, "pie_test", 4096, nullptr, 2, nullptr, kCore) == pdPASS) return true;
    result.store(Result::NoMemory, std::memory_order_release);
    return false;
}

const char* Status() {
    switch (result.load(std::memory_order_acquire)) {
        case Result::Idle: return "idle";
        case Result::Running: return "running";
        case Result::Passed: return "passed";
        case Result::NoMemory: return "no_memory";
        case Result::TimedOut: return "timeout";
        case Result::Mismatch: return "register_mismatch";
    }
    return "unknown";
}

unsigned CompletedRounds() {
    return completed.load(std::memory_order_relaxed);
}

} // namespace modules::s3_pie_stress
#endif
