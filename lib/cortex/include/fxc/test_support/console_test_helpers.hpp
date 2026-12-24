// SPDX-License-Identifier: MPL-2.0
// Copyright (c) Foxie Products, LLC

#pragma once

#include <cstring>
#include <string>

#include "fxc/console.hpp"
#include "fxc/console_transport_memory.hpp"

namespace fxc::test_support {

inline void FeedConsole(Console& console, MemoryConsoleTransport& transport, const char* bytes) {
    if (!bytes) {
        return;
    }

    transport.PushBytes(bytes, std::strlen(bytes));
    console.Update();
}

inline void PressEnter(Console& console, MemoryConsoleTransport& transport) {
    transport.PushChar('\r');
    console.Update();
}

inline void RunCommand(Console& console, MemoryConsoleTransport& transport, const char* cmd) {
    FeedConsole(console, transport, cmd);
    PressEnter(console, transport);
}

class ConsoleOutputCapture final {
  public:
    void Attach(MemoryConsoleTransport& transport) {
        transport.SetOutputCallback([this](const char* data, const size_t len) {
            if (!data || len == 0) {
                return;
            }

            m_output.append(data, len);
        });
    }

    void Clear() { m_output.clear(); }

    const std::string& Str() const { return m_output; }

  private:
    std::string m_output;
};

} // namespace fxc::test_support
