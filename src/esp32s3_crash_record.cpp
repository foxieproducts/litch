#if defined(ARDUINO) && defined(LITCH_ESP32S3) && defined(__XTENSA__)
#include <esp_attr.h>
#include <esp_private/panic_internal.h>
#include <esp_private/panic_reason.h>
#include <xtensa_context.h>
#include "runtime/crash_record_internal.hpp"

namespace runtime::crash_record {
extern volatile Retained g_crashRetained;
extern volatile Retained g_crashSample;
extern volatile uint8_t g_crashElf[8];
extern volatile uint32_t g_crashElfValid;
namespace {
uint32_t entered;
// Panic-time comparisons must remain available with the flash cache disabled.
DRAM_ATTR const ReasonPrefixes reasonPrefixes = {
    "assert failed: ", "abort() was called at PC 0x", " on core ",
    "***ERROR*** A stack overflow in task ", " has been detected.",
    "Stack smashing protect failure!", "Mem alloc fail. size 0x", " caps 0x"
};
struct DramReader {
    uintptr_t base;
    __attribute__((always_inline)) bool operator()(size_t offset, char& c) const {
        if (!DramReadable(base, offset)) return false;
        c = *reinterpret_cast<const volatile char*>(base + offset);
        return true;
    }
};
static_assert(PANIC_RSN_DEBUGEXCEPTION == 1 && PANIC_RSN_DOUBLEEXCEPTION == 2 &&
              PANIC_RSN_KERNELEXCEPTION == 3 && PANIC_RSN_COPROCEXCEPTION == 4 &&
              PANIC_RSN_INTWDT_CPU0 == 5 && PANIC_RSN_INTWDT_CPU1 == 6 &&
              PANIC_RSN_CACHEERR == 7, "pinned SDK pseudo reason ABI");
__attribute__((always_inline)) inline bool Internal(const void* p, size_t size) {
    const uintptr_t a = reinterpret_cast<uintptr_t>(p);
    return (a & 3U) == 0U && a >= 0x3fc88000U && a < 0x3fd00000U && size <= 0x3fd00000U - a;
}
static_assert(offsetof(XtExcFrame, pc) == 4 && offsetof(XtExcFrame, a0) == 12,
              "pinned Xtensa exception frame");
}
}
extern "C" [[noreturn]] void litch_arduino_panic_handler(panic_info_t*);
extern "C" [[noreturn]] void IRAM_ATTR __wrap_esp_panic_handler(panic_info_t* info) {
    using namespace runtime::crash_record;
    uint32_t previous = 1U;
    const uint32_t expected = 0U;
    asm volatile("wsr %2, scompare1\n\ts32c1i %0, %1, 0"
                 : "+a"(previous) : "a"(&entered), "a"(expected) : "memory");
    if (previous == 0U) {
        auto& r = g_crashRetained;
        r.magic = 0U;
        auto* dst = reinterpret_cast<volatile uint8_t*>(&r.evidence);
        const auto* src = reinterpret_cast<const volatile uint8_t*>(&g_crashSample.evidence);
        const uint32_t sampleChecksum = g_crashSample.checksum;
        const bool sampleValid = g_crashSample.magic == Magic;
        for (size_t i = 0; i < sizeof(Evidence); ++i) dst[i] = src[i];
        if (!sampleValid || g_crashSample.magic != Magic ||
            Checksum(r.evidence) != sampleChecksum || g_crashSample.checksum != sampleChecksum) {
            for (size_t i = 0; i < sizeof(Evidence); ++i) dst[i] = 0U;
        }
        auto& e = r.evidence;
        e.flags &= ~ElfValid;
        if (g_crashElfValid == 1U) {
            for (unsigned i = 0; i < 8; ++i) e.elf[i] = g_crashElf[i];
            e.flags |= ElfValid;
        }
        e.core = e.category = 255U;
        e.cause = e.pc = e.returnPc = 0U;
        if (Internal(info, sizeof(*info))) {
            if (info->core >= 0 && info->core < 2) e.core = static_cast<uint8_t>(info->core);
            if (info->exception >= PANIC_EXCEPTION_DEBUG && info->exception <= PANIC_EXCEPTION_FAULT)
                e.category = static_cast<uint8_t>(info->exception);
            const bool abort = g_panic_abort || info->exception == PANIC_EXCEPTION_ABORT;
            if (abort) {
                e.flags |= Aborted;
                if (g_panic_abort) {
                    // Match only bounded internal-DRAM details. Never retain text.
                    e.category = PANIC_EXCEPTION_ABORT;
                    const auto reason = ClassifyAbort(
                        DramReader{reinterpret_cast<uintptr_t>(g_panic_abort_details)}, reasonPrefixes);
                    if (reason.code != 0U) {
                        e.cause = reason.code;
                        e.flags |= ReasonValid;
                        if (reason.pcValid) { e.pc = reason.pc; e.flags |= PcValid; }
                    }
                }
            } else if (Internal(info->frame, sizeof(XtExcFrame))) {
                const auto* f = static_cast<const volatile XtExcFrame*>(info->frame);
                if (info->pseudo_excause) {
                    const uint32_t reason = PseudoReason(f->exccause);
                    if (reason != 0U) { e.cause = reason; e.flags |= ReasonValid; }
                } else if (info->exception == PANIC_EXCEPTION_FAULT) {
                    e.cause = f->exccause;
                    e.flags |= CauseValid;
                    if (Executable(f->pc)) { e.pc = f->pc; e.flags |= PcValid; }
                    const uint32_t ret = (f->a0 & 0x3fffffffU) | 0x40000000U;
                    if (f->a0 != 0U && Executable(ret)) { e.returnPc = ret; e.flags |= ReturnValid; }
                }
            }
        }
        Commit(r);
    }
    litch_arduino_panic_handler(info);
}
#endif
