#pragma once

#include "fxc/console.hpp"

namespace modules {

// Optional, bounded text only. The Console owns its fortune cursor.
bool RegisterFoxConsoleCommand(fxc::Console& console);

} // namespace modules
