// SPDX-License-Identifier: MPL-2.0
// Copyright (c) Foxie Products, LLC

#pragma once

#include <cstddef>
#include <cstdint>

#include "fxc/logger.hpp"

namespace fxc
{

struct HexDumpOptions
{
    size_t bytesPerLine = 16;
    size_t maxBytes = 128;
    bool showAscii = true;
    bool showAddress = true;
    uint8_t addressBytes = 4;
    size_t startOffset = 0;
    fxc::Level level = fxc::Level::DEBUG;
};

// \brief Log a hex dump using the Cortex logger.
void LogHexDump(const void* data,
                size_t len,
                const char* label = nullptr,
                const HexDumpOptions& options = {});

} // namespace fxc
