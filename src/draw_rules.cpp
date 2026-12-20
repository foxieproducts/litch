#include "modules/draw_rules.hpp"

#include <cctype>
#include <cstddef>
#include <cstring>

#include "modules/chess_strings.hpp"
#include <litch_max/classic_chess_search.hpp>

namespace modules {

namespace {

enum class SquareColor : uint8_t {
    Light = 0,
    Dark = 1,
};

struct MaterialSummary {
    uint8_t whiteKnights = 0;
    uint8_t blackKnights = 0;
    uint8_t bishops = 0;
    uint8_t bishopLightSquares = 0;
    uint8_t bishopDarkSquares = 0;
    bool hasPawn = false;
    bool hasRook = false;
    bool hasQueen = false;
    bool valid = false;
    uint8_t pawns[2]{};
    uint8_t rooks[2]{};
    uint8_t queens[2]{};
    uint8_t bishopsBySide[2]{};
    uint8_t kings[2]{};
};

SquareColor GetSquareColor(const uint8_t rank, const uint8_t file) {
    return (((rank + file) & 1U) == 0U) ? SquareColor::Light : SquareColor::Dark;
}

bool TrySummarizeMaterial(const char* fen, MaterialSummary& outSummary, char* board = nullptr) {
    outSummary = MaterialSummary{};
    if (board != nullptr) std::memset(board, 0, 64U);
    if (fen == nullptr || fen[0] == '\0') {
        return false;
    }

    uint8_t rank = 0;
    uint8_t file = 0;
    for (const char* p = fen; *p != '\0' && *p != ' '; ++p) {
        const char c = *p;
        if (c == '/') {
            if (file != 8U || rank >= 7U) {
                return false;
            }
            ++rank;
            file = 0;
            continue;
        }

        if (c >= '1' && c <= '8') {
            file = static_cast<uint8_t>(file + static_cast<uint8_t>(c - '0'));
            if (file > 8U) {
                return false;
            }
            continue;
        }

        const bool isPiece = ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'));
        if (!isPiece || rank >= 8U || file >= 8U) {
            return false;
        }

        const uint8_t side = c >= 'a' && c <= 'z' ? 1U : 0U;
        switch (c) {
            case 'P':
            case 'p':
                outSummary.hasPawn = true;
                ++outSummary.pawns[side];
                break;
            case 'R':
            case 'r':
                outSummary.hasRook = true;
                ++outSummary.rooks[side];
                break;
            case 'Q':
            case 'q':
                outSummary.hasQueen = true;
                ++outSummary.queens[side];
                break;
            case 'N':
                ++outSummary.whiteKnights;
                break;
            case 'n':
                ++outSummary.blackKnights;
                break;
            case 'B':
            case 'b':
                ++outSummary.bishops;
                ++outSummary.bishopsBySide[side];
                if (GetSquareColor(rank, file) == SquareColor::Light) {
                    ++outSummary.bishopLightSquares;
                } else {
                    ++outSummary.bishopDarkSquares;
                }
                break;
            case 'K':
            case 'k':
                ++outSummary.kings[side];
                break;
            default:
                return false;
        }

        if (board != nullptr) board[rank * 8U + file] = c;
        ++file;
        if (file > 8U) {
            return false;
        }
    }

    if (rank != 7U || file != 8U || outSummary.kings[0] != 1U || outSummary.kings[1] != 1U)
        return false;
    outSummary.valid = true;
    return true;
}

} // namespace

bool TryBuildFenPositionKey4(const char* fen, fxe::FixedString<96>& outKey) {
    outKey.Clear();

    if (fen == nullptr || fen[0] == '\0') {
        return false;
    }

    char buf[96] = {};
    size_t w = 0;

    // Copy <placement> <side> <castling> <ep>
    // i.e. stop before the 4th space character.
    uint8_t spaces = 0;
    for (const char* p = fen; *p != '\0'; ++p) {
        const char c = *p;
        if (c == ' ') {
            if (spaces == 3U) {
                break;
            }
            ++spaces;
        }

        if (w + 1U >= sizeof(buf)) {
            return false;
        }
        buf[w] = c;
        ++w;
    }

    if (spaces < 3U) {
        return false;
    }

    buf[w] = '\0';
    return outKey.Assign(buf) && !outKey.Empty();
}

uint8_t CountThreefoldRepetition(const char* currentFen,
                                 const char* const* historyFens,
                                 const uint8_t historyCount) {
    if (currentFen == nullptr || currentFen[0] == '\0') {
        return 0;
    }
    if (historyFens == nullptr || historyCount == 0U) {
        return 0;
    }

    uint8_t count = 0;
    for (uint8_t i = 0; i < historyCount; ++i) {
        const char* fen = historyFens[i];
        if (fen == nullptr || fen[0] == '\0') {
            continue;
        }

        if (SameClassicRepetitionPosition(currentFen, fen)) {
            ++count;
        }
    }

    return count;
}

bool SameClassicRepetitionPosition(const char* leftFen, const char* rightFen) {
    fxe::FixedString<96> left, right;
    if (!TryBuildFenPositionKey4(leftFen, left) ||
        !TryBuildFenPositionKey4(rightFen, right)) return false;
    if (left.Equals(right.View())) return true;
    const char* leftEp = std::strrchr(left.CStr(), ' ');
    const char* rightEp = std::strrchr(right.CStr(), ' ');
    if (leftEp == nullptr || rightEp == nullptr) return false;
    const size_t prefix = static_cast<size_t>(leftEp - left.CStr());
    if (prefix != static_cast<size_t>(rightEp - right.CStr()) ||
        std::memcmp(left.CStr(), right.CStr(), prefix) != 0) return false;
    // Board, side and castling are already exact. PositionKey differs only in
    // its final effective-EP byte here; this is not general hash adjudication.
    uint64_t leftKey = 0U, rightKey = 0U;
    return litch_max::classic_chess::TryPositionKey(leftFen, leftKey) &&
           litch_max::classic_chess::TryPositionKey(rightFen, rightKey) && leftKey == rightKey;
}

uint16_t NextHalfmoveClockPlies(const char* preMoveFen,
                                const uint16_t priorHalfmoveClockPlies,
                                const uint8_t fromSquare,
                                const uint8_t toSquare,
                                const bool captureSquareValid,
                                const uint8_t captureSquare) {
    char movedPiece = '\0';
    if (!TryGetFenPieceAtSquare(preMoveFen, fromSquare, movedPiece)) {
        // Defensive: if we can't determine the moved piece, avoid falsely
        // advancing toward a 50-move draw.
        return 0;
    }

    const char movedLower = static_cast<char>(std::tolower(static_cast<unsigned char>(movedPiece)));
    const bool isPawnMove = (movedLower == 'p');
    if (isPawnMove) {
        return 0;
    }

    if (captureSquareValid) {
        return 0;
    }

    char capturedPiece = '\0';
    const bool isCapture = TryGetFenPieceAtSquare(preMoveFen, toSquare, capturedPiece);
    if (isCapture) {
        return 0;
    }

    (void)captureSquare;

    const uint32_t next = static_cast<uint32_t>(priorHalfmoveClockPlies) + 1U;
    return (next > 0xFFFFU) ? 0xFFFFU : static_cast<uint16_t>(next);
}

bool IsInsufficientMaterialDraw(const char* fen) {
    MaterialSummary summary;
    if (!TrySummarizeMaterial(fen, summary) || !summary.valid) {
        return false;
    }

    if (summary.hasPawn || summary.hasRook || summary.hasQueen) {
        return false;
    }

    const uint8_t totalKnights = static_cast<uint8_t>(summary.whiteKnights + summary.blackKnights);
    const uint8_t totalMinors = static_cast<uint8_t>(summary.bishops + totalKnights);

    if (totalMinors == 0U) {
        return true;
    }

    if (totalMinors == 1U) {
        return true;
    }

    if (totalKnights == 0U && summary.bishops != 0U) {
        const bool bishopsAllLight = (summary.bishopDarkSquares == 0U);
        const bool bishopsAllDark = (summary.bishopLightSquares == 0U);
        return bishopsAllLight || bishopsAllDark;
    }

    return false;
}

bool IsProvenUnableToMate(const char* fen, const bool white) {
    MaterialSummary summary;
    if (!TrySummarizeMaterial(fen, summary)) return false;
    if (summary.hasPawn && IsProvenDeadPawnPosition(fen)) return true;
    const uint8_t own = white ? 0U : 1U;
    const uint8_t other = static_cast<uint8_t>(1U - own);
    if (summary.pawns[own] || summary.rooks[own] || summary.queens[own]) return false;
    const uint8_t knights = white ? summary.whiteKnights : summary.blackKnights;
    const uint8_t opposingKnights = white ? summary.blackKnights : summary.whiteKnights;
    if (knights != 0U) {
        // A single knight cannot mate a bare king or king with queens. Other
        // opposing units can supply a self-blocker; two own knights can mate.
        return knights == 1U && summary.bishopsBySide[own] == 0U &&
               summary.pawns[other] == 0U && summary.rooks[other] == 0U &&
               summary.bishopsBySide[other] == 0U && opposingKnights == 0U;
    }
    if (summary.bishopsBySide[own] != 0U) {
        // Bishop-only checks cannot mate without access to the other square
        // color. Opposing pawns, knights or opposite-color bishops can help.
        return !summary.hasPawn && summary.whiteKnights == 0U && summary.blackKnights == 0U &&
               (summary.bishopLightSquares == 0U || summary.bishopDarkSquares == 0U);
    }
    return true; // A king alone can never give a legal check.
}

bool IsProvenDeadPawnPosition(const char* fen) {
    MaterialSummary summary;
    char board[64]{};
    if (!TrySummarizeMaterial(fen, summary, board) || !summary.hasPawn ||
        summary.hasQueen || summary.hasRook || summary.bishops != 0U ||
        summary.whiteKnights != 0U || summary.blackKnights != 0U) return false;
    const char* fields = std::strchr(fen, ' ');
    if (fields == nullptr || (std::strncmp(fields, " w - - ", 7U) != 0 &&
                              std::strncmp(fields, " b - - ", 7U) != 0)) return false;

    uint8_t kings[2]{};
    uint64_t attacks[2]{};
    for (uint8_t square = 0U; square < 64U; ++square) {
        const char piece = board[square];
        if (piece == 'K' || piece == 'k') {
            kings[piece == 'K' ? 0U : 1U] = square;
            continue;
        }
        if (piece != 'P' && piece != 'p') continue;
        const int rank = square / 8U, file = square % 8U;
        if (rank == 0 || rank == 7) return false;
        const bool white = piece == 'P';
        const int forward = static_cast<int>(square) + (white ? -8 : 8);
        // A king can move away. Only pawn blockers establish a fixed chain.
        if (board[forward] != 'P' && board[forward] != 'p') return false;
        for (const int delta : {-1, 1}) {
            if (file + delta < 0 || file + delta >= 8) continue;
            const uint8_t target = static_cast<uint8_t>(forward + delta);
            attacks[white ? 0U : 1U] |= UINT64_C(1) << target;
            if (board[target] == (white ? 'p' : 'P')) return false;
        }
    }
    const int kingRankDistance = static_cast<int>(kings[0] / 8U) - static_cast<int>(kings[1] / 8U);
    const int kingFileDistance = static_cast<int>(kings[0] % 8U) - static_cast<int>(kings[1] % 8U);
    if (kingRankDistance >= -1 && kingRankDistance <= 1 &&
        kingFileDistance >= -1 && kingFileDistance <= 1) return false;

    for (uint8_t side = 0U; side < 2U; ++side) {
        const uint64_t enemyAttacks = attacks[1U - side];
        if ((enemyAttacks & (UINT64_C(1) << kings[side])) != 0ULL) return false;
        uint8_t queue[64]{};
        uint8_t head = 0U, tail = 1U;
        queue[0] = kings[side];
        uint64_t visited = UINT64_C(1) << kings[side];
        while (head < tail) {
            const uint8_t current = queue[head++];
            const int rank = current / 8U, file = current % 8U;
            for (int dr = -1; dr <= 1; ++dr) {
                for (int df = -1; df <= 1; ++df) {
                    if ((dr == 0 && df == 0) || rank + dr < 0 || rank + dr >= 8 ||
                        file + df < 0 || file + df >= 8) continue;
                    const uint8_t target = static_cast<uint8_t>((rank + dr) * 8 + file + df);
                    const uint64_t bit = UINT64_C(1) << target;
                    if ((enemyAttacks & bit) != 0ULL) continue;
                    if (board[target] == (side == 0U ? 'p' : 'P')) return false;
                    if (board[target] == 'p' || board[target] == 'P' || (visited & bit) != 0ULL) continue;
                    // Ignoring the other king grants extra reach, so failure
                    // to reach a first capture remains a conservative proof.
                    visited |= bit;
                    queue[tail++] = target;
                }
            }
        }
    }
    // No pawn can move until a capture, and neither king can make the first
    // capture. Fixed pawns cannot newly check a legally moving king; kings
    // cannot give legal checks to each other. Therefore mate is unreachable.
    return true;
}

} // namespace modules
