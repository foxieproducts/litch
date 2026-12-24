// SPDX-License-Identifier: MPL-2.0
// Copyright (c) Foxie Products, LLC

#include "fxc/heap_stats.hpp"

#if defined(ARDUINO) && (defined(ARDUINO_ARCH_ESP32) || defined(ESP_PLATFORM))
#include <Arduino.h>
#else
#if !defined(ARDUINO) && defined(__APPLE__)
#include <malloc/malloc.h>
#endif
#endif

namespace fxc {

HeapStats GetHeapStats() {
    HeapStats out;

#if defined(ARDUINO) && (defined(ARDUINO_ARCH_ESP32) || defined(ESP_PLATFORM))
    out.supported = true;
    out.totalBytes = static_cast<uint64_t>(ESP.getHeapSize());
    out.freeBytes = static_cast<uint64_t>(ESP.getFreeHeap());
    out.minFreeBytes = static_cast<uint64_t>(ESP.getMinFreeHeap());
    out.usedBytes = (out.totalBytes >= out.freeBytes) ? (out.totalBytes - out.freeBytes) : 0;
    return out;
#else
#if !defined(ARDUINO) && defined(__APPLE__)
    out.supported = true;

    malloc_statistics_t stats;
    malloc_zone_t* zone = malloc_default_zone();
    if (zone) {
        malloc_zone_statistics(zone, &stats);
        out.totalBytes = static_cast<uint64_t>(stats.size_allocated);
        out.usedBytes = static_cast<uint64_t>(stats.size_in_use);
        out.freeBytes = (out.totalBytes >= out.usedBytes) ? (out.totalBytes - out.usedBytes) : 0;
    }

    return out;
#else
    // Unsupported platform for now.
    return out;
#endif
#endif
}

} // namespace fxc
