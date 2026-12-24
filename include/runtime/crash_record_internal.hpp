#pragma once
#include <cstddef>
#include <cstdint>
#include "fxc/crash_record.hpp"

namespace runtime::crash_record {
// Cortex owns the retained layout and publication barrier. Address ranges
// and parsing of IDF-specific panic strings belong to the S3 adapter.
using fxc::crash_record::Flag;
using fxc::crash_record::CauseValid;
using fxc::crash_record::PcValid;
using fxc::crash_record::ReturnValid;
using fxc::crash_record::MemoryValid;
using fxc::crash_record::OtaActive;
using fxc::crash_record::Aborted;
using fxc::crash_record::ElfValid;
using fxc::crash_record::ReasonValid;
using fxc::crash_record::Evidence;
using fxc::crash_record::Magic;
using fxc::crash_record::Retained;
using fxc::crash_record::OptedIn;
using fxc::crash_record::Checksum;
using fxc::crash_record::Commit;
using fxc::crash_record::Publish;
using fxc::crash_record::Intact;
using fxc::crash_record::Valid;
using fxc::crash_record::Consume;
using fxc::crash_record::Encode;
using fxc::crash_record::AppendIncident;

#define CRASH_INLINE inline __attribute__((always_inline))
CRASH_INLINE bool Executable(uint32_t pc) {
    return (pc >= 0x40000000U && pc < 0x40070000U) ||
           (pc >= 0x40370000U && pc < 0x403e0000U) ||
           (pc >= 0x42000000U && pc < 0x44000000U);
}
// Prefix data is supplied from internal DRAM on the target. No string library
// calls or flash-resident literals are needed by the panic parser.
struct ReasonPrefixes {
    char assertion[sizeof("assert failed: ")];
    char abortPc[sizeof("abort() was called at PC 0x")];
    char core[sizeof(" on core ")];
    char overflow[sizeof("***ERROR*** A stack overflow in task ")];
    char overflowEnd[sizeof(" has been detected.")];
    char smash[sizeof("Stack smashing protect failure!")];
    char allocation[sizeof("Mem alloc fail. size 0x")];
    char caps[sizeof(" caps 0x")];
};
CRASH_INLINE bool DramReadable(uintptr_t base, size_t offset) {
    return base >= 0x3fc88000U && base < 0x3fd00000U && offset < 0x3fd00000U - base;
}
struct Reason {
    uint32_t code, pc;
    bool pcValid;
};
template <typename Reader, size_t N>
CRASH_INLINE bool Match(const Reader& read, size_t& pos, const char (&prefix)[N]) {
    for (size_t i = 0; i + 1 < N; ++i) {
        char c;
        if (!read(pos, c) || c != prefix[i]) return false;
        ++pos;
    }
    return true;
}
template <typename Reader>
CRASH_INLINE bool HexWord(const Reader& read, size_t& pos, uint32_t& word) {
    word = 0;
    for (unsigned i = 0; i < 8; ++i) {
        char c;
        if (!read(pos++, c)) return false;
        unsigned v;
        if (c >= '0' && c <= '9') v = unsigned(c - '0');
        else if (c >= 'a' && c <= 'f') v = unsigned(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') v = unsigned(c - 'A' + 10);
        else return false;
        word = (word << 4U) | v;
    }
    return true;
}
template <typename Reader>
CRASH_INLINE bool End(const Reader& read, size_t pos) {
    char c;
    return read(pos, c) && c == '\0';
}
CRASH_INLINE uint32_t PseudoReason(uint32_t cause) {
    return cause >= 1U && cause <= 7U ? cause : 0U;
}
template <typename Reader>
CRASH_INLINE Reason ClassifyAbort(const Reader& read, const ReasonPrefixes& p) {
    size_t pos = 0;
    uint32_t pc = 0;
    if (Match(read, pos, p.abortPc)) {
        if (!HexWord(read, pos, pc) || !Match(read, pos, p.core)) return {};
        char core;
        if (!read(pos++, core) || (core != '0' && core != '1') || !End(read, pos)) return {};
        return {0x104U, pc, Executable(pc)};
    }
    pos = 0;
    if (Match(read, pos, p.assertion)) {
        // Silent assertions carry a PC. Normal assertions contain a location
        // and expression; validate the SDK's :line (expression) suffix.
        size_t start = pos;
        char c;
        if (read(pos, c) && c == '0') {
            if (!read(pos++, c) || !read(pos++, c) || c != 'x' ||
                !HexWord(read, pos, pc) || !End(read, pos)) return {};
            return {0x100U, pc, Executable(pc)};
        }
        bool location = false;
        for (pos = start; pos < 192; ++pos) {
            if (!read(pos, c) || c == '\0') return {};
            if (c != ':' || pos == start) continue;
            size_t q = pos + 1;
            char digit;
            if (!read(q, digit) || digit < '0' || digit > '9') continue;
            do { ++q; if (q >= 192 || !read(q, digit)) return {}; }
            while (digit >= '0' && digit <= '9');
            if (digit != ' ' || !read(++q, digit) || digit != '(') continue;
            for (++q; q < 192; ++q) {
                if (!read(q, digit) || digit == '\0') return {};
                if (digit == ')' && End(read, q + 1)) { location = true; break; }
            }
            if (location) break;
        }
        return location ? Reason{0x100U, 0U, false} : Reason{};
    }
    pos = 0;
    if (Match(read, pos, p.smash) && End(read, pos)) return {0x102U, 0U, false};
    pos = 0;
    if (Match(read, pos, p.allocation)) {
        uint32_t ignored;
        if (HexWord(read, pos, ignored) && Match(read, pos, p.caps) &&
            HexWord(read, pos, ignored) && End(read, pos)) return {0x103U, 0U, false};
        return {};
    }
    pos = 0;
    if (Match(read, pos, p.overflow)) {
        // The SDK inserts a task name. Bound the scan and never retain it.
        const size_t start = pos;
        for (; pos < start + 64; ++pos) {
            char c;
            if (!read(pos, c) || c == '\0') return {};
            if (c == ' ' && pos > start) {
                size_t end = pos;
                if (Match(read, end, p.overflowEnd) && End(read, end)) return {0x101U, 0U, false};
            }
        }
    }
    return {};
}
#undef CRASH_INLINE
}
