#pragma once

#include <cstdint>

namespace fxc {
class Console;
}

namespace firmware {
// Temporary failure19 diagnostic; remove after the USB cause is established.
void PrintUsbBootProbe(fxc::Console& console);
void PrintUsbIrqProbe(fxc::Console& console);
void RecordUsbBootPrecharge(uint32_t nominalUs, uint32_t pulses);
void RecordUsbBootFirstNonzeroRender();
void RecordUsbBootServicesReady();
}
