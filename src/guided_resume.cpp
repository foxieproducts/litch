#include "modules/guided_resume.hpp"
#include <algorithm>
#include <cstdlib>

#include "foxie_embedded/byte_order.hpp"
namespace modules::guided_resume {

namespace {

uint8_t Piece(const game_history::Position& p, int sq) {
    return (p.bytes[sq / 2] >> ((sq % 2) * 4)) & 15;
}

bool Attacked(const game_history::Position& p, int king, bool byBlack) {
    for (int sq = 0; sq < 64; ++sq) {
        const uint8_t piece = Piece(p, sq);
        if (!piece || (piece > 6) != byBlack)
            continue;
        const int type = (piece - 1) % 6 + 1, dr = king / 8 - sq / 8, df = king % 8 - sq % 8;
        const int ar = std::abs(dr), af = std::abs(df);
        if (type == 1 && dr == (byBlack ? 1 : -1) && af == 1)
            return true;
        if (type == 2 && ar * af == 2)
            return true;
        if (type == 6 && std::max(ar, af) == 1)
            return true;
        if (!((type == 3 && ar == af) || (type == 4 && (!dr || !df)) ||
              (type == 5 && (ar == af || !dr || !df))))
            continue;
        const int rstep = (dr > 0) - (dr < 0), fstep = (df > 0) - (df < 0);
        bool clear = true;
        for (int r = sq / 8 + rstep, f = sq % 8 + fstep; r != king / 8 || f != king % 8;
             r += rstep, f += fstep) {
            if (Piece(p, r * 8 + f)) {
                clear = false;
                break;
            }
        }
        if (clear)
            return true;
    }
    return false;
}

bool LegalBoard(const Request& q) {
    int kings[2] = {-1, -1}, counts[2] = {0, 0}, pawns[2] = {0, 0};
    for (int sq = 0; sq < 64; ++sq) {
        const uint8_t piece = Piece(q.position, sq);
        if (!piece)
            continue;
        const int side = piece > 6, type = (piece - 1) % 6 + 1;
        if (++counts[side] > 16)
            return false;
        if (type == 1 && (++pawns[side] > 8 || sq / 8 == 0 || sq / 8 == 7))
            return false;
        if (type == 6) {
            if (kings[side] >= 0)
                return false;
            kings[side] = sq;
        }
    }
    if (q.variant == game_history::Variant::Classic && (kings[0] < 0 || kings[1] < 0))
        return false;
    if (kings[0] < 0 && kings[1] < 0)
        return false;
    const uint8_t flags = q.position.bytes[32];
    if ((flags & 2) && (Piece(q.position, 60) != 6 || Piece(q.position, 63) != 4))
        return false;
    if ((flags & 4) && (Piece(q.position, 60) != 6 || Piece(q.position, 56) != 4))
        return false;
    if ((flags & 8) && (Piece(q.position, 4) != 12 || Piece(q.position, 7) != 10))
        return false;
    if ((flags & 16) && (Piece(q.position, 4) != 12 || Piece(q.position, 0) != 10))
        return false;
    const bool black = flags & 1;
    const uint8_t ep = q.position.bytes[33];
    if (ep != 255 && (Piece(q.position, ep) || ep / 8 != (black ? 5 : 2) ||
                      Piece(q.position, ep + (black ? -8 : 8)) != (black ? 1 : 7)))
        return false;
    // A legal Classic predecessor cannot leave its own king attacked. Duck
    // deliberately permits check and adjacent kings.
    return q.variant != game_history::Variant::Classic ||
           !Attacked(q.position, kings[black ? 0 : 1], black);
}
}  // namespace


bool SameRequest(const Request& left, const Request& right) {
    return left.id == right.id && left.position.bytes == right.position.bytes &&
           left.baseGame == right.baseGame && left.baseRevision == right.baseRevision &&
           left.timer == right.timer && left.balances == right.balances &&
           left.whiteMs == right.whiteMs && left.blackMs == right.blackMs &&
           left.sourcePly == right.sourcePly && left.variant == right.variant;
}

bool Decode(const uint8_t* b, size_t n, Request& out) {
    if (!b || n != REQUEST_BYTES || b[0] != 1 || b[2] > 6 || b[84] > 1)
        return false;
    Request q;
    q.variant = static_cast<game_history::Variant>(b[1]);
    q.timer = b[2];
    q.id = fxe::ReadU32LE(b + 3);
    std::copy_n(b + 7, 16, q.baseGame.bytes.begin());
    q.baseRevision = 0;
    for (unsigned i = 0; i < 8; ++i)
        q.baseRevision |= uint64_t(b[23 + i]) << (8 * i);
    q.sourcePly = fxe::ReadU16LE(b + 31);
    std::copy_n(b + 33, 43, q.position.bytes.begin());
    q.whiteMs = fxe::ReadU32LE(b + 76);
    q.blackMs = fxe::ReadU32LE(b + 80);
    q.balances = b[84] != 0;
    fxe::FixedString<litch_max::FEN_BUFFER_CAPACITY> fen;
    uint8_t duck = 255;
    if (!q.id || !game_history::IsValidGameId(q.baseGame) || !q.baseRevision ||
        q.baseRevision > game_history::MAX_LINE_REVISION || q.sourcePly > 4096 ||
        !game_history::DecodePosition(q.position, q.variant, fen, duck))
        return false;
    if (q.balances
            ? (q.variant != game_history::Variant::Classic || !q.timer || !q.whiteMs || !q.blackMs)
            : (q.whiteMs || q.blackMs))
        return false;
    if (!LegalBoard(q))
        return false;
    out = q;
    return true;
}

uint64_t Occupancy(const game_history::Position& p) {
    uint64_t bits = 0;
    for (unsigned sq = 0; sq < 64; ++sq)
        if ((p.bytes[sq / 2] >> ((sq % 2) * 4)) & 15)
            bits |= uint64_t(1) << sq;
    if (p.bytes[42] < 64)
        bits |= uint64_t(1) << p.bytes[42];
    return bits;
}
}  // namespace modules::guided_resume
