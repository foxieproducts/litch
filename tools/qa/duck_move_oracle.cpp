// Call the same public Duck move, mobility and FEN APIs as the board.
#include <cstddef>
#include <cstdint>
#include <cstring>

#include "litch_max/duck_chess_rules.hpp"

extern "C" bool duck_moves(const char* fen, uint8_t duck, uint64_t* targets) {
    for (uint8_t square = 0; square < 64U; ++square) {
        if (!litch_max::GetDuckLegalDestinationsMask(fen, duck, square, targets[square]))
            return false;
    }
    return true;
}

extern "C" bool duck_has_move(const char* fen, uint8_t duck) {
    return litch_max::HasAnyDuckChessMove(fen, duck);
}

extern "C" int duck_play(const char* fen, uint8_t duck, const char* move, char* after, std::size_t capacity) {
    litch_max::DuckChessMoveResult applied;
    if (!litch_max::TryApplyDuckMove(fen, duck, move, applied)) return -1;
    const auto length = std::strlen(applied.resultingFen.CStr());
    if (length >= capacity) return -1;
    std::memcpy(after, applied.resultingFen.CStr(), length + 1U);
    return applied.capturedKing ? 1 : 0;
}
