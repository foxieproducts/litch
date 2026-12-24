// SPDX-License-Identifier: MPL-2.0
// Copyright (c) Foxie Products, LLC
#pragma once

#include <cstdint>

// Existing product category IDs and wire tokens are part of the Litch app contract.
namespace modules::setting_category {
inline constexpr uint8_t Display = 0;
inline constexpr uint8_t Animation = 1;
inline constexpr uint8_t Behavior = 2;
inline constexpr uint8_t Clock = 3;
inline constexpr uint8_t Hardware = 4;
inline constexpr uint8_t Internal = 5;
} // namespace modules::setting_category
