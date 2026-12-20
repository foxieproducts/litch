#pragma once
#include "runtime/crash_record_internal.hpp"
namespace runtime::crash_record {
// Task-context initialization consumes the previous record once per boot.
void BeginBoot();
void Sample(uint32_t uptimeMs, bool otaActive, uint32_t otaReceived);
bool Previous(Evidence& out);
}
