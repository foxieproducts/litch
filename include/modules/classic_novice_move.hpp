#pragma once

#include <litch_max/classic_chess_search.hpp>

#include "modules/vs_cpu_difficulty.hpp"

namespace modules {

inline char ClassicPromotionSuffix(const uint8_t piece) {
    switch (piece) {
        case MCUMAX_QUEEN: return 'q';
        case MCUMAX_ROOK: return 'r';
        case MCUMAX_BISHOP: return 'b';
        case MCUMAX_KNIGHT: return 'n';
        default: return '\0';
    }
}

// The board and its phone worker use the same seed and legal iteration order.
// Sampling the iterator keeps each legal promotion distinct.
inline ClassicThinkCandidate SampleClassicNoviceMove(
    mcumax_position& root, const ThinkConfig& config) {
    ClassicThinkCandidate choice;
    const uint8_t percent = QuickClassicRandomMovePercent(config.difficulty);
    uint32_t state = config.rngSeed == 0U ? 1U : config.rngSeed;
    const auto sample = [&state]() {
        state ^= state << 13U;
        state ^= state >> 17U;
        state ^= state << 5U;
        return state;
    };
    if (percent == 0U || sample() % 100U >= percent) return choice;

    mcumax_position_iterator iterator{};
    mcumax_position_iterator_init(&iterator);
    mcumax_position_move move{};
    uint32_t count = 0U;
    while (mcumax_position_iterator_next_legal(&root, &iterator, &move)) {
        ++count;
        if (sample() % count != 0U) continue;
        choice.fromSquare = (move.from >> 4U) * 8U + (move.from & 7U);
        choice.toSquare = (move.to >> 4U) * 8U + (move.to & 7U);
        choice.promotion = ClassicPromotionSuffix(move.promotion);
    }
    return choice;
}

} // namespace modules
