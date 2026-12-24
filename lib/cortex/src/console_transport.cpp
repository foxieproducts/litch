// SPDX-License-Identifier: MPL-2.0
// Copyright (c) Foxie Products, LLC

#include "fxc/console_transport.hpp"

#include <cstring>

void fxc::IConsoleTransport::WriteString(const char* s) {
    if (!s) {
        return;
    }
    Write(s, std::strlen(s));
}
