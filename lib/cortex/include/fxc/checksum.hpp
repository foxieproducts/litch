// SPDX-License-Identifier: MPL-2.0
// Copyright (c) Foxie Products, LLC

#pragma once

#include <cstddef>
#include <cstdint>

#if (defined(ESP_PLATFORM) || defined(ARDUINO_ARCH_ESP32)) && __has_include(<esp_rom_crc.h>)
#include <esp_rom_crc.h>
#endif

namespace fxc {

// CRC of concatenated byte sequences from their finalized CRCs and the second
// sequence length. Zero second length preserves firstCrc; CRC of empty is 0.
// Fixed flash-resident shift powers keep each combination bounded without heap.
uint32_t CombineCrc32(uint32_t firstCrc, uint32_t secondCrc, size_t secondBytes);

inline uint8_t Checksum8(const uint8_t* data, const size_t size, const uint8_t seed = 0) {
    if (!data || size == 0) {
        return seed;
    }

    uint8_t sum = seed;
    for (size_t i = 0; i < size; ++i) {
        sum = static_cast<uint8_t>(sum + data[i]);
    }
    return sum;
}

inline uint16_t Crc16Ccitt(const uint8_t* data, const size_t size, const uint16_t seed = 0xFFFF) {
    if (!data || size == 0) {
        return seed;
    }

    uint16_t crc = seed;
    for (size_t i = 0; i < size; ++i) {
        crc ^= static_cast<uint16_t>(data[i]) << 8;
        for (uint8_t bit = 0; bit < 8; ++bit) {
            if ((crc & 0x8000U) != 0) {
                crc = static_cast<uint16_t>((crc << 1) ^ 0x1021U);
            } else {
                crc = static_cast<uint16_t>(crc << 1);
            }
        }
    }
    return crc;
}

// Extend an uncomplemented IEEE CRC-32 state across one chunk.
inline uint32_t UpdateCrc32(uint32_t state, const uint8_t* data, const size_t size) {
    if (!data || size == 0) {
        return state;
    }

#if (defined(ESP_PLATFORM) || defined(ARDUINO_ARCH_ESP32)) && __has_include(<esp_rom_crc.h>)
    // Espressif's ROM API complements the register on both entry and exit.
    return ~esp_rom_crc32_le(~state, data, size);
#else
    for (size_t i = 0; i < size; ++i) {
        state ^= static_cast<uint32_t>(data[i]);
        for (uint8_t bit = 0; bit < 8; ++bit) {
            const uint32_t mask = (state & 1U) ? 0xEDB88320U : 0U;
            state = (state >> 1) ^ mask;
        }
    }
    return state;
#endif
}

inline uint32_t Crc32(const uint8_t* data, const size_t size, const uint32_t seed = 0xFFFFFFFFU) {
    if (!data || size == 0) return seed;
#if (defined(ESP_PLATFORM) || defined(ARDUINO_ARCH_ESP32)) && __has_include(<esp_rom_crc.h>)
    // The ROM result is already finalized. Call it directly to keep the
    // ESP32's size-optimized build from stacking both public CRC wrappers.
    return esp_rom_crc32_le(~seed, data, size);
#else
    return ~UpdateCrc32(seed, data, size);
#endif
}

} // namespace fxc
