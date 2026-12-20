#pragma once

#include <cstdint>

#include <litch_max/chess_notation.hpp>
#include "modules/engine.hpp"

namespace modules::game_persistence_vs_cpu_internal {

bool IsParsedMoveLegalInCurrentPosition(IEngine& engine,
                                        uint8_t fromSquare,
                                        uint8_t toSquare);

// A foreground CPU may take its configured novice choice from this exact
// result. Ponder, fallback and validation callers consume the supplied move.
bool TryChooseClassicCpuMove(IEngine& engine, const UciMove& searched,
                             litch_max::ParsedUciMove& outParsed, UciMove& outUci,
                             bool playNoviceChoice = false);

} // namespace modules::game_persistence_vs_cpu_internal
