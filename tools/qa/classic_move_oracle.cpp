// Host-only bridge from the independent rules oracle to the shipped Classic game API.
#include <cstddef>
#include <cstdint>
#include <cstring>

#include "litch_max/classic_game.hpp"

namespace {
litch_max::ClassicGame game;

uint16_t Square(uint8_t square88) {
    return (7U - (square88 >> 4U)) * 8U + (square88 & 7U);  // python-chess uses a1 = 0
}

uint16_t Promotion(uint8_t piece) {
    switch (piece) {
        case MCUMAX_KNIGHT: return 2U;
        case MCUMAX_BISHOP: return 3U;
        case MCUMAX_ROOK: return 4U;
        case MCUMAX_QUEEN: return 5U;
        default: return 0U;
    }
}
}

extern "C" bool oracle_reset(const char* fen) {
    game.Reset();
    return game.SetFen(fen);
}

extern "C" bool oracle_play(const char* move) { return game.ApplyUciMove(move); }

extern "C" bool oracle_fen(char* out, std::size_t length) { return game.GetFen(out, length); }

extern "C" int oracle_moves(uint16_t* out, unsigned capacity, unsigned* flags) {
    litch_max::ClassicPosition root{};
    if (!game.Import(root)) return -1;
    const auto before = root;
    mcumax_position_iterator cursor;
    mcumax_position_iterator_init(&cursor);
    mcumax_position_move move{};
    unsigned count = 0U;
    while (mcumax_position_iterator_next_legal(&root, &cursor, &move)) {
        if (count == capacity) return -1;
        out[count++] = Square(move.from) | (Square(move.to) << 6U) | (Promotion(move.promotion) << 12U);
    }
    if (std::memcmp(&before, &root, sizeof(root)) != 0) return -1;
    const auto side = game.GetSideToMove();
    *flags = unsigned(side == litch_max::SideToMove::White) | (unsigned(game.IsInCheck(side)) << 1U);
    if (count == 0U) *flags |= (unsigned(game.IsInCheckmate(side)) << 2U) | (unsigned(game.IsInStalemate(side)) << 3U);
    return static_cast<int>(count);
}
