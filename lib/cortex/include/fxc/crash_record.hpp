// SPDX-License-Identifier: MPL-2.0
// Copyright (c) Foxie Products, LLC
#pragma once

#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace fxc::crash_record {

enum Flag : std::uint8_t {
  CauseValid = 1U,
  PcValid = 2U,
  ReturnValid = 4U,
  MemoryValid = 8U,
  OtaActive = 16U,
  Aborted = 32U,
  ElfValid = 64U,
  ReasonValid = 128U,
};

struct Evidence {
  std::uint8_t flags;
  std::uint8_t core;
  std::uint8_t category;
  std::uint32_t cause;
  std::uint32_t pc;
  std::uint32_t returnPc;
  std::uint32_t uptimeMs;
  std::uint32_t freeHeap;
  std::uint32_t minHeap;
  std::uint32_t stackBytes;
  std::uint32_t otaReceived;
  std::uint8_t elf[8];
};

static_assert(offsetof(Evidence, cause) == 4U && sizeof(Evidence) == 44U,
              "crash evidence wire and retained layout is stable");

constexpr std::uint32_t Magic = 0x43525331U;

struct Retained {
  std::uint32_t magic;
  std::uint32_t checksum;
  Evidence evidence;
};

#define FXC_CRASH_RECORD_INLINE inline __attribute__((always_inline))

FXC_CRASH_RECORD_INLINE bool OptedIn(std::uint32_t request) {
  return (request & 0xff000000U) == 0xd1000000U &&
         (request & 0x00ffffffU) != 0U;
}

FXC_CRASH_RECORD_INLINE std::uint32_t Checksum(const volatile Evidence &e) {
  const auto *bytes = reinterpret_cast<const volatile std::uint8_t *>(&e);
  std::uint32_t hash = 2166136261U;
  for (std::size_t index = 0U; index < sizeof(Evidence); ++index) {
    hash = (hash ^ bytes[index]) * 16777619U;
  }
  return hash;
}

FXC_CRASH_RECORD_INLINE void Commit(volatile Retained &retained) {
  retained.checksum = Checksum(retained.evidence);
#if defined(__XTENSA__)
  asm volatile("memw" : : : "memory");
#else
  __atomic_thread_fence(__ATOMIC_RELEASE);
#endif
  retained.magic = Magic;
}

FXC_CRASH_RECORD_INLINE void Publish(volatile Retained &retained,
                                     const Evidence &evidence) {
  retained.magic = 0U;
  auto *destination = reinterpret_cast<volatile std::uint8_t *>(
      &retained.evidence);
  const auto *source = reinterpret_cast<const std::uint8_t *>(&evidence);
  for (std::size_t index = 0U; index < sizeof(Evidence); ++index) {
    destination[index] = source[index];
  }
  Commit(retained);
}

FXC_CRASH_RECORD_INLINE bool Intact(const volatile Retained &retained) {
  return retained.magic == Magic &&
         retained.checksum == Checksum(retained.evidence);
}

FXC_CRASH_RECORD_INLINE bool Valid(const volatile Retained &retained,
                                   bool panic, const std::uint8_t *elf) {
  if (!panic || elf == nullptr || !Intact(retained) ||
      (retained.evidence.flags & ElfValid) == 0U ||
      ((retained.evidence.flags & CauseValid) != 0U &&
       (retained.evidence.flags & ReasonValid) != 0U)) {
    return false;
  }
  for (unsigned index = 0U; index < 8U; ++index) {
    if (retained.evidence.elf[index] != elf[index]) {
      return false;
    }
  }
  return true;
}

FXC_CRASH_RECORD_INLINE bool Consume(volatile Retained &retained, bool panic,
                                     const std::uint8_t *elf,
                                     Evidence &out) {
  const bool valid = Valid(retained, panic, elf);
  if (valid) {
    auto *destination = reinterpret_cast<std::uint8_t *>(&out);
    const auto *source = reinterpret_cast<const volatile std::uint8_t *>(
        &retained.evidence);
    for (std::size_t index = 0U; index < sizeof(Evidence); ++index) {
      destination[index] = source[index];
    }
  }
  retained.magic = 0U;
  return valid;
}

inline void Encode(const Evidence &evidence, std::uint8_t *out) {
  out[0] = 1U;
  out[1] = evidence.flags;
  out[2] = evidence.core;
  out[3] = evidence.category;
  const std::uint32_t words[] = {
      evidence.cause, evidence.pc, evidence.returnPc, evidence.uptimeMs,
      evidence.freeHeap, evidence.minHeap, evidence.stackBytes,
      evidence.otaReceived};
  for (unsigned word = 0U; word < 8U; ++word) {
    for (unsigned byte = 0U; byte < 4U; ++byte) {
      out[4U + word * 4U + byte] =
          static_cast<std::uint8_t>(words[word] >> (8U * byte));
    }
  }
  for (unsigned index = 0U; index < 8U; ++index) {
    out[36U + index] = evidence.elf[index];
  }
}

inline std::size_t AppendIncident(std::uint8_t *out, std::size_t capacity,
                                  std::size_t base, std::uint32_t request,
                                  const Evidence *evidence) {
  if (out == nullptr || base != 136U || base > capacity) {
    return 0U;
  }
  if (evidence == nullptr || !OptedIn(request)) {
    return base;
  }
  if (capacity - base < sizeof(Evidence)) {
    return 0U;
  }
  Encode(*evidence, out + base);
  return base + sizeof(Evidence);
}

#undef FXC_CRASH_RECORD_INLINE

} // namespace fxc::crash_record
