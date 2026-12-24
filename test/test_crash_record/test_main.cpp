#include "runtime/crash_record_internal.hpp"
#include <cstdio>
using namespace runtime::crash_record;
namespace {
constexpr ReasonPrefixes prefixes = {
    "assert failed: ", "abort() was called at PC 0x", " on core ",
    "***ERROR*** A stack overflow in task ", " has been detected.",
    "Stack smashing protect failure!", "Mem alloc fail. size 0x", " caps 0x"
};
struct Reader {
    const char* data;
    size_t length;
    uintptr_t base;
    bool operator()(size_t offset, char& c) const {
        if (offset >= length || !DramReadable(base, offset)) return false;
        c = data[offset];
        return true;
    }
};
template <size_t N>
Reason Parse(const char (&s)[N], uintptr_t base = 0x3fc90000U) {
    return ClassifyAbort(Reader{s, N, base}, prefixes);
}
}
int main() {
    int failures = 0;
    auto check = [&](bool ok, const char* name) {
        if (!ok) { ++failures; std::printf("[FAIL] %s\n", name); }
    };
    Evidence e{};
    e.flags = CauseValid | PcValid | ReturnValid | MemoryValid | OtaActive | ElfValid;
    e.core = 1; e.category = 4; e.cause = 28; e.pc = 0x42001234; e.returnPc = 0x40371234;
    e.uptimeMs = 123; e.freeHeap = 456; e.minHeap = 321; e.stackBytes = 789;
    e.otaReceived = 656205; e.elf[0] = 42;
    uint8_t wire[44]{};
    Encode(e, wire);
    check(wire[0] == 1 && wire[1] == e.flags && wire[2] == 1 && wire[3] == 4 &&
          wire[8] == 0x34 && wire[9] == 0x12 && wire[10] == 0x00 && wire[11] == 0x42 &&
          wire[32] == 0x4d && wire[33] == 0x03 && wire[34] == 0x0a && wire[36] == 42,
          "wire layout and little endian");
    check(OptedIn(0xd1000001) && OptedIn(0xd1ffffff) && !OptedIn(0xd1000000) &&
          !OptedIn(0x01000001), "opt in requires nonzero counter");
    check(!Executable(0x3fc90000) && !Executable(0xffffffff) && Executable(0x42000000),
          "only executable PC ranges");
    Retained r{}; Publish(r, e);
    check(Valid(r, true, e.elf), "matching panic and image");
    check(!Valid(r, false, e.elf), "clean boot rejects stale record");
    uint8_t other[8]{};
    check(!Valid(r, true, other), "different image rejected");
    Evidence consumed{};
    check(Consume(r, true, e.elf, consumed) && consumed.pc == e.pc &&
          !Consume(r, true, e.elf, consumed), "same-image panic consumed once");
    Publish(r, e);
    check(!Consume(r, false, e.elf, consumed) && !Intact(r),
          "clean reset discards prior crash evidence");
    Publish(r, e);
    check(!Consume(r, true, other, consumed) && !Intact(r),
          "changed image discards prior crash evidence");
    Publish(r, e);
    r.evidence.pc ^= 1;
    check(!Valid(r, true, e.elf), "torn record rejected");
    Evidence empty{}; empty.core = 255; empty.category = 255;
    Encode(empty, wire);
    check(wire[1] == 0 && wire[2] == 255 && wire[3] == 255 && wire[8] == 0 && wire[36] == 0,
          "unknown values zero");
    check(PseudoReason(0) == 0 && PseudoReason(1) == 1 && PseudoReason(7) == 7 &&
          PseudoReason(8) == 0 && PseudoReason(0xffffffffU) == 0, "pseudo reason range");
    auto a = Parse("abort() was called at PC 0x42001234 on core 1");
    check(a.code == 0x104 && a.pcValid && a.pc == 0x42001234, "abort caller");
    a = Parse("assert failed: 0x40371234");
    check(a.code == 0x100 && a.pcValid && a.pc == 0x40371234, "silent assertion caller");
    a = Parse("assert failed: function file.c:42 (expression)");
    check(a.code == 0x100 && !a.pcValid, "normal assertion no guessed PC");
    a = Parse("***ERROR*** A stack overflow in task loop has been detected.");
    check(a.code == 0x101 && !a.pcValid, "FreeRTOS overflow");
    check(Parse("Stack smashing protect failure!").code == 0x102, "stack smashing");
    check(Parse("Mem alloc fail. size 0x00001000 caps 0x00000804").code == 0x103,
          "allocation failure");
    check(Parse("abort() was called at PC 0x4200123 on core 1").code == 0 &&
          Parse("abort() was called at PC 0x42001234 on core 2").code == 0 &&
          Parse("abort() was called at PC 0x42001234 on core 1 extra").code == 0 &&
          Parse("assert failed: 0x420012345").code == 0 &&
          Parse("assert failed: 0x4200123z").code == 0 &&
          Parse("assert failed: ").code == 0 &&
          Parse("Stack smashing protect failure! extra").code == 0 &&
          Parse("Mem alloc fail. size 0x00001000 caps 0x0000080z").code == 0 &&
          Parse("***ERROR*** A stack overflow in task x has been detected").code == 0,
          "short and lookalike strings rejected");
    a = Parse("abort() was called at PC 0x3fc90000 on core 0");
    check(a.code == 0x104 && !a.pcValid, "non-executable caller suppressed");
    check(Parse("Stack smashing protect failure!", 0x42000000U).code == 0 &&
          Parse("Stack smashing protect failure!", 0x3fcffff0U).code == 0 &&
          !DramReadable(0x3fd00000U, 0) && !DramReadable(0xffffffffU, 1),
          "untrusted and boundary pointers rejected");
    Evidence classified{};
    classified.flags = ReasonValid | Aborted | PcValid;
    classified.cause = 0x104U; classified.pc = 0x42001234U;
    Encode(classified, wire);
    check(wire[1] == (ReasonValid | Aborted | PcValid) && wire[4] == 4 &&
          wire[5] == 1 && wire[6] == 0 && wire[8] == 0x34,
          "classified reason uses existing cause word and bit seven");
    Evidence mixed{}; mixed.flags = ElfValid | CauseValid | ReasonValid;
    for (unsigned i = 0; i < 8; ++i) mixed.elf[i] = e.elf[i];
    Publish(r, mixed);
    check(!Valid(r, true, e.elf), "reason and hardware cause are mutually exclusive");
    std::printf("[CRASH_RECORD] failures=%d\n", failures);
    return failures ? 1 : 0;
}
