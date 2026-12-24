// SPDX-License-Identifier: MPL-2.0
// Copyright (c) Foxie Products, LLC

#include "fxc/console.hpp"

#include "fxc/logger.hpp"

namespace fxc {

void Console::InstallBuiltinLogs() {
    auto logsCmd = [this](const Args&) -> bool {
        fxc::DumpBufferedLines([this](const char* line) { PrintLn("%s", line); });
        return true;
    };
    RegisterCommand("logs", "Show buffered logs", logsCmd);
}

} // namespace fxc
