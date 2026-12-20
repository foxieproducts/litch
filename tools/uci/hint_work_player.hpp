#pragma once

#include <cstdint>
#include "modules/litch_max_engine.hpp"

// Sample the cold, stable-idle human Hint publication at measured board work.
void RunColdHintWorkSample(modules::LitchMaxEngine& engine, modules::ThinkConfig config, uint32_t work);
