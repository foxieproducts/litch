#include "runtime/crash_record.hpp"
#if defined(ARDUINO) && defined(LITCH_ESP32S3)
#include <esp_app_desc.h>
#include <esp_attr.h>
#include <esp_heap_caps.h>
#include <esp_system.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#endif

namespace runtime::crash_record {
#if defined(ARDUINO) && defined(LITCH_ESP32S3)
volatile Retained g_crashRetained __attribute__((section(".rtc_noinit"), used));
volatile Retained g_crashSample{};
volatile uint8_t g_crashElf[8]{};
volatile uint32_t g_crashElfValid = 0U;
namespace {
Evidence previous{};
bool previousValid = false;
uint8_t imageId[8]{};
bool imageValid = false;
}
void BeginBoot() {
    const auto* desc = esp_app_get_description();
    uint8_t any = 0U;
    if (desc) {
        for (unsigned i = 0; i < 8; ++i) { imageId[i] = desc->app_elf_sha256[i]; any |= imageId[i]; }
    }
    imageValid = any != 0U;
    for (unsigned i = 0; i < 8; ++i) g_crashElf[i] = imageId[i];
    __atomic_thread_fence(__ATOMIC_RELEASE);
    g_crashElfValid = imageValid ? 1U : 0U;
    previousValid = imageValid && Valid(g_crashRetained, esp_reset_reason() == ESP_RST_PANIC, imageId);
    if (previousValid) {
        auto* dst = reinterpret_cast<uint8_t*>(&previous);
        const auto* src = reinterpret_cast<const volatile uint8_t*>(&g_crashRetained.evidence);
        for (size_t i = 0; i < sizeof(previous); ++i) dst[i] = src[i];
    }
    // Consume even on a clean boot or mismatch so stale RTC data cannot reappear.
    g_crashRetained.magic = 0U;
    Sample(0U, false, 0U);
}
void Sample(uint32_t uptimeMs, bool otaActive, uint32_t otaReceived) {
    Evidence e{};
    e.core = e.category = 255U;
    if (imageValid) {
        e.flags |= ElfValid;
        for (unsigned i = 0; i < 8; ++i) e.elf[i] = imageId[i];
    }
    // The initial boot sample carries only the image identity.
    if (uptimeMs != 0U) {
        e.flags |= MemoryValid;
        e.uptimeMs = uptimeMs;
        e.freeHeap = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        e.minHeap = heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        e.stackBytes = uxTaskGetStackHighWaterMark(nullptr);
    }
    if (otaActive) { e.flags |= OtaActive; e.otaReceived = otaReceived; }
    Publish(g_crashSample, e);
}
bool Previous(Evidence& out) {
    if (!previousValid) return false;
    out = previous;
    return true;
}
#else
void BeginBoot() {}
void Sample(uint32_t, bool, uint32_t) {}
bool Previous(Evidence&) { return false; }
#endif
}
