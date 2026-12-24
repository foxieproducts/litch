#pragma once

#include "fxc/logger.hpp"

namespace logger {

using fxc::ClearBufferedLines;
using fxc::Debug;
using fxc::DumpBufferedLines;
using fxc::Error;
using fxc::GetMinLevel;
using fxc::Info;
using fxc::Level;
using fxc::OutputLineCallback;
using fxc::RawLine;
using fxc::SetMinLevel;
using fxc::SetOutputLineCallback;
using fxc::Trace;
using fxc::Warn;

} // namespace logger
