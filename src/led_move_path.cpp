#include "modules/led_move_path.hpp"

#include <algorithm>
#include <cstdlib>

namespace modules::led_move_path {
namespace {

uint64_t Bit(uint8_t square) { return UINT64_C(1) << square; }

// The dominant coordinate is integral at every step. On a half tie in the
// other coordinate, the even checkerboard square survives reversal and rotation.
void Straight(Path& path, uint8_t from, int dr, int df) {
    const int steps = std::max(std::abs(dr), std::abs(df));
    for (int i = 0; i <= steps; ++i) {
        const int r = (from / 8) * steps + dr * i;
        const int f = (from % 8) * steps + df * i;
        const int odd = (r / steps + f / steps) & 1;
        const int rank = r / steps + (2 * (r % steps) + odd > steps);
        const int file = f / steps + (2 * (f % steps) + odd > steps);
        path.squares[path.count++] = static_cast<uint8_t>(rank * 8 + file);
    }
}

void Knight(Path& path, uint8_t from, uint8_t to, int dr, int df, uint64_t blocked) {
    const int rankStep = dr > 0 ? 8 : -8;
    const int fileStep = df > 0 ? 1 : -1;
    const bool rankLong = std::abs(dr) == 2;
    const int major = rankLong ? rankStep : fileStep;
    const int minor = rankLong ? fileStep : rankStep;
    const uint8_t alongLong = static_cast<uint8_t>(from + major);
    const uint8_t longCorner = static_cast<uint8_t>(from + 2 * major);
    const uint8_t shortCorner = static_cast<uint8_t>(from + minor);
    const uint8_t alongBoth = static_cast<uint8_t>(from + minor + major);
    auto cost = [blocked](uint8_t first, uint8_t second) {
        return ((blocked & Bit(first)) != 0) + ((blocked & Bit(second)) != 0);
    };
    // Two complete Ls, then the split long leg. Strict comparisons preserve
    // the ordinary long-first L when equally clear choices exist.
    uint8_t first = alongLong, second = longCorner;
    int best = cost(alongLong, longCorner);
    const int shortFirst = cost(shortCorner, alongBoth);
    if (shortFirst < best) {
        first = shortCorner;
        second = alongBoth;
        best = shortFirst;
    }
    if (cost(alongLong, alongBoth) < best) {
        first = alongLong;
        second = alongBoth;
    }
    path.squares[0] = from;
    path.squares[1] = first;
    path.squares[2] = second;
    path.squares[3] = to;
    path.count = 4;
}

uint64_t RotatedMask(uint64_t mask) {
    uint64_t rotated = 0;
    for (int i = 0; i < 64; ++i) {
        rotated = (rotated << 1) | (mask & 1);
        mask >>= 1;
    }
    return rotated;
}

// Run breadth-first in one orientation for both directions of travel. Within
// a distance layer, prefer the smallest sum of distances from the geometric
// straight line (the common length denominator cancels).
bool FindDuckDetour(Path& path, uint8_t from, uint8_t to, uint64_t blocked) {
    uint8_t start = std::min(from, to), goal = std::max(from, to);
    const int endpointSum = start + goal;
    const uint64_t rotatedMask = endpointSum >= 63 ? RotatedMask(blocked) : 0;
    const bool symmetric = endpointSum == 63 && rotatedMask == blocked;
    const bool rotate = endpointSum > 63 || (endpointSum == 63 && rotatedMask < blocked);
    if (rotate) {
        std::swap(start, goal);
        start = 63 - start;
        goal = 63 - goal;
        blocked = rotatedMask;
    }

    std::array<uint8_t, 64> distance, parent;
    std::array<uint16_t, 64> deviation;
    distance.fill(255);
    distance[start] = 0;
    deviation[start] = 0;
    // The result's square buffer holds the BFS queue until reconstruction.
    auto& queue = path.squares;
    queue[0] = start;
    unsigned tail = 1;
    const int dr = goal / 8 - start / 8, df = goal % 8 - start % 8;
    for (unsigned head = 0; head < tail; ++head) {
        const uint8_t here = queue[head];
        if (here == goal) break;
        const uint8_t nextDepth = distance[here] + 1;
        for (int rank = std::max(0, here / 8 - 1); rank <= std::min(7, here / 8 + 1); ++rank) {
            for (int file = std::max(0, here % 8 - 1); file <= std::min(7, here % 8 + 1); ++file) {
                const uint8_t next = static_cast<uint8_t>(rank * 8 + file);
                if (distance[next] < nextDepth || (blocked & Bit(next))) continue;
                const int offset = std::abs((rank - start / 8) * df - (file - start % 8) * dr);
                const auto candidate = static_cast<uint16_t>(deviation[here] + offset);
                if (distance[next] == 255) {
                    distance[next] = nextDepth;
                    queue[tail++] = next;
                } else if (candidate >= deviation[next]) {
                    continue;
                }
                deviation[next] = candidate;
                parent[next] = here;
            }
        }
    }
    if (distance[goal] == 255) return false;

    uint8_t end = goal;
    if (symmetric) {
        // A path equal to its own rotated reverse must cross a central
        // diagonal. Mirror a shortest half when such a shortest route exists.
        // When both diagonals are blocked, undo still retraces the clear detour.
        for (const uint8_t center : {27, 28, 35, 36}) {
            if (2 * distance[center] + 1 != distance[goal]) continue;
            if (end == goal || deviation[center] < deviation[end]) end = center;
        }
    }
    path.count = distance[end] + 1;
    uint8_t square = end;
    for (unsigned i = path.count - 1; i > 0; --i) {
        path.squares[i] = square;
        square = parent[square];
    }
    path.squares[0] = start;
    if (end != goal) {
        for (int i = path.count - 1; i >= 0; --i) path.squares[path.count++] = 63 - path.squares[i];
    }
    if (rotate) {
        for (unsigned i = 0; i < path.count; ++i) path.squares[i] = 63 - path.squares[i];
    }
    if (path.squares[0] != from) std::reverse(path.squares.begin(), path.squares.begin() + path.count);
    return true;
}

} // namespace

Path Build(uint8_t from, uint8_t to, Kind kind, uint64_t occupiedOrProtected) {
    Path path;
    if (from >= 64 || to >= 64 || from == to) return path;
    const int dr = to / 8 - from / 8, df = to % 8 - from % 8;
    const int ranks = std::abs(dr), files = std::abs(df);
    if (kind == Kind::Knight) {
        if ((ranks == 2 && files == 1) || (ranks == 1 && files == 2)) {
            Knight(path, from, to, dr, df, occupiedOrProtected);
        }
        return path;
    }
    if (kind != Kind::Line && kind != Kind::Duck) return path;
    if (kind == Kind::Line && dr && df && ranks != files) return path;
    Straight(path, from, dr, df);
    if (kind == Kind::Duck) {
        const uint64_t blocked = occupiedOrProtected & ~(Bit(from) | Bit(to));
        for (unsigned i = 1; i + 1 < path.count; ++i) {
            if (blocked & Bit(path.squares[i])) {
                if (!FindDuckDetour(path, from, to, blocked)) {
                    // With disconnected endpoints, show the original straight
                    // route on outer rails and leave protected cues to their owner.
                    path.count = 0;
                    Straight(path, from, dr, df);
                }
                break;
            }
        }
    }
    return path;
}

} // namespace modules::led_move_path
