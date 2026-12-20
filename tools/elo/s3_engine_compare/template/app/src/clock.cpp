#include "bench.hpp"
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
namespace {
bool running;
int64_t beginUs;
uint64_t countCycles;
uint32_t lastCycle, stackStart, stackBottom;
int64_t lastYield;
uint32_t Cycles() {
    uint32_t value;
    asm volatile("rsr.ccount %0" : "=a"(value));
    return value;
}
uint32_t StackPointer() {
    uint32_t value;
    asm volatile("mov %0, a1" : "=a"(value));
    return value;
}
void Sample() {
    const uint32_t now = Cycles();
    countCycles += static_cast<uint32_t>(now - lastCycle);
    lastCycle = now;
    const uint32_t sp = StackPointer();
    if (sp < stackBottom) stackBottom = sp;
}
}
extern "C" uint64_t bench_now_us() {
    if (running) Sample();
    return static_cast<uint64_t>(esp_timer_get_time());
}
extern "C" void bench_cooperate() {
    const int64_t now = bench_now_us();
    if (now - lastYield >= 250000) {
        vTaskDelay(1); // Give the CPU0 idle watchdog task time in both engines.
        lastYield = esp_timer_get_time();
    }
}
namespace bench {
void StartClock() {
    countCycles = 0;
    lastCycle = Cycles();
    stackBottom = stackStart = StackPointer();
    lastYield = beginUs = esp_timer_get_time();
    running = true;
}
Metrics EndClock() {
    const auto end = bench_now_us();
    running = false;
    return {end - static_cast<uint64_t>(beginUs), countCycles, stackStart - stackBottom};
}
}
