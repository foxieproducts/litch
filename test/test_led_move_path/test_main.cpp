#include "modules/led_move_path.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <initializer_list>

namespace {
using modules::led_move_path::Build;
using modules::led_move_path::Kind;
using modules::led_move_path::Path;

uint64_t Bit(int square) { return UINT64_C(1) << square; }
int Steps(int a, int b) { return std::max(std::abs(a / 8 - b / 8), std::abs(a % 8 - b % 8)); }

void Check(bool value, const char* message, int from = 0, int to = 0) {
    if (value) return;
    std::fprintf(stderr, "led_move_path (%d -> %d): %s\n", from, to, message);
    std::exit(1);
}

uint64_t Rotate(uint64_t mask) {
    uint64_t result = 0;
    for (int i = 0; i < 64; ++i) {
        if (mask & Bit(i)) result |= Bit(63 - i);
    }
    return result;
}

bool Matches(const Path& a, const Path& b, bool reverse = false, bool rotate = false) {
    if (a.count != b.count) return false;
    for (int i = 0; i < a.count; ++i) {
        const int square = a.squares[reverse ? a.count - i - 1 : i];
        if (b.squares[i] != (rotate ? 63 - square : square)) return false;
    }
    return true;
}

bool Matches(const Path& path, std::initializer_list<unsigned> squares) {
    return path.count == squares.size() && std::equal(squares.begin(), squares.end(), path.squares.begin());
}

// Independent oracle: choose the nearest center among all 64 squares at each
// sample fraction. Equidistant nearest centers prefer the even-colored square.
Path StraightOracle(int from, int to) {
    const int steps = Steps(from, to);
    Path path;
    for (int i = 0; i <= steps; ++i) {
        int best = 1000000, chosen = 0;
        for (int square = 0; square < 64; ++square) {
            const int r = steps * (square / 8 - from / 8) - i * (to / 8 - from / 8);
            const int f = steps * (square % 8 - from % 8) - i * (to % 8 - from % 8);
            const int cost = 2 * (r * r + f * f) + ((square / 8 + square % 8) & 1);
            if (cost < best) { best = cost; chosen = square; }
        }
        path.squares[path.count++] = static_cast<uint8_t>(chosen);
    }
    return path;
}

int ClearDistance(int from, int to, uint64_t blocked) {
    constexpr uint64_t fileA = UINT64_C(0x0101010101010101);
    constexpr uint64_t fileH = fileA << 7;
    const uint64_t allowed = ~blocked | Bit(from) | Bit(to);
    uint64_t reached = Bit(from);
    for (int step = 1; step < 64; ++step) {
        const uint64_t horizontal = reached | ((reached & ~fileA) >> 1) | ((reached & ~fileH) << 1);
        const uint64_t next = (horizontal | (horizontal >> 8) | (horizontal << 8)) & allowed;
        if (next & Bit(to)) return step;
        if (next == reached) break;
        reached = next;
    }
    return -1;
}

void TestKnight(int from, int to) {
    const int dr = to / 8 - from / 8, df = to % 8 - from % 8;
    if (std::abs(dr * df) != 2) {
        Check(Build(from, to, Kind::Knight, 0).count == 0, "invalid knight", from, to);
        return;
    }
    const int rank = dr > 0 ? 8 : -8, file = df > 0 ? 1 : -1;
    // Enumerate the orderings of the three orthodox legs independently.
    const int longer = std::abs(dr) == 2 ? rank : file;
    const int shorter = std::abs(dr) == 2 ? file : rank;
    const int legs[3][3] = {{longer, longer, shorter}, {shorter, longer, longer}, {longer, shorter, longer}};
    const std::array<int, 4> cells{from + longer, from + 2 * longer, from + shorter, from + longer + shorter};
    // Exhaust every possible combination of intermediate blockers and both endpoints.
    for (unsigned pattern = 0; pattern < 64; ++pattern) {
        uint64_t blocked = 0;
        for (unsigned i = 0; i < cells.size(); ++i) {
            if (pattern & (1U << i)) blocked |= Bit(cells[i]);
        }
        if (pattern & 16) blocked |= Bit(from);
        if (pattern & 32) blocked |= Bit(to);
        Path expected;
        int best = 3;
        for (const auto& route : legs) {
            Path trial;
            int square = from, crossings = 0;
            trial.squares[trial.count++] = static_cast<uint8_t>(square);
            for (const int leg : route) {
                square += leg;
                trial.squares[trial.count++] = static_cast<uint8_t>(square);
                if (square != to && (blocked & Bit(square))) ++crossings;
            }
            if (crossings < best) { expected = trial; best = crossings; }
        }
        const Path path = Build(from, to, Kind::Knight, blocked);
        Check(Matches(expected, path), "knight clearance and L tie", from, to);
        Check(Matches(path, Build(63 - from, 63 - to, Kind::Knight, Rotate(blocked)), false, true),
              "knight rotation", from, to);
    }
}

void TestDuck(int from, int to, const Path& direct, uint64_t mask) {
    const Path path = Build(from, to, Kind::Duck, mask);
    Check(path.count >= 2 && path.count <= 64 && path.squares[0] == from &&
          path.squares[path.count - 1] == to, "Duck endpoints", from, to);
    uint64_t visited = Bit(from);
    for (int i = 1; i < path.count; ++i) {
        const int square = path.squares[i];
        Check(square < 64 && Steps(path.squares[i - 1], square) == 1 && !(visited & Bit(square)),
              "Duck adjacent, unique cells", from, to);
        visited |= Bit(square);
    }
    const uint64_t blocked = mask & ~(Bit(from) | Bit(to));
    const int distance = ClearDistance(from, to, blocked);
    uint64_t directCells = 0;
    for (int i = 1; i + 1 < direct.count; ++i) directCells |= Bit(direct.squares[i]);
    if (!(directCells & blocked) || distance < 0) {
        Check(Matches(direct, path), "Duck preserves straight or disconnected rail fallback", from, to);
    } else {
        Check(path.count == distance + 1 && !(visited & blocked), "Duck shortest clear route", from, to);
    }
    Check(Matches(path, Build(to, from, Kind::Duck, mask), true), "Duck reversal", from, to);
    if (from + to != 63 || Rotate(blocked) != blocked || !(directCells & blocked) || distance < 0) {
        Check(Matches(path, Build(63 - from, 63 - to, Kind::Duck, Rotate(mask)), false, true),
              "Duck 180-degree rotation", from, to);
    }
}

void TestDuckFixtures() {
    Check(Matches(Build(0, 10, Kind::Duck, 0), {0, 9, 10}) &&
          Matches(Build(1, 11, Kind::Duck, 0), {1, 2, 11}),
          "half-cell ties choose the same checkerboard color in both directions");
    Check(Matches(Build(27, 29, Kind::Duck, Bit(28) | Bit(20)), {27, 36, 29}),
          "a block on e5 and e6 makes d5 -> e4 -> f5 the sole shortest route");
    // The clear route closest to a8 -> h8 returns to rank 8 as soon as possible.
    Check(Matches(Build(0, 7, Kind::Duck, Bit(3)), {0, 1, 2, 11, 4, 5, 6, 7}),
          "detours minimize perpendicular deviation among shortest routes");

    const std::initializer_list<unsigned> corridor{0, 1, 10, 19, 27, 36, 44, 53, 62, 63};
    uint64_t clear = 0;
    for (const auto square : corridor) clear |= Bit(square);
    const Path center = Build(0, 63, Kind::Duck, ~clear);
    Check(Matches(center, corridor), "a central crossing retraces under both reversal and rotation");
    Check(Matches(center, Build(63, 0, Kind::Duck, ~clear), false, true), "symmetric clear corridor");
    const uint64_t closedCenter = Bit(27) | Bit(28) | Bit(35) | Bit(36);
    const Path around = Build(0, 63, Kind::Duck, closedCenter);
    TestDuck(0, 63, StraightOracle(0,63), closedCenter);
    Check(Matches(around, Build(63, 0, Kind::Duck, closedCenter), true),
          "undo retraces the clear side when every center crossing is blocked");
    TestDuck(1, 57, StraightOracle(1,57), UINT64_C(0xff) << 24);
}

} // namespace

int main() {
    for (const Kind kind : {Kind::Line, Kind::Knight, Kind::Duck}) {
        Check(Build(255, 0, kind, 0).count == 0 && Build(0, 64, kind, 0).count == 0 &&
              Build(17, 17, kind, 0).count == 0, "invalid endpoints");
    }
    Check(Build(0, 8, static_cast<Kind>(255), 0).count == 0, "invalid path kind");
    for (int from = 0; from < 64; ++from) {
        for (int to = 0; to < 64; ++to) {
            if (from == to) continue;
            TestKnight(from, to);
            const Path direct = StraightOracle(from, to);
            const int ranks = std::abs(to / 8 - from / 8), files = std::abs(to % 8 - from % 8);
            const Path orthodox = Build(from, to, Kind::Line, UINT64_MAX);
            if (ranks == 0 || files == 0 || ranks == files) {
                Check(Matches(orthodox, direct), "orthodox ray ignores blockers", from, to);
            } else {
                Check(orthodox.count == 0, "invalid orthodox ray", from, to);
            }
            for (const uint64_t mask : {UINT64_C(0), UINT64_MAX, UINT64_C(0x113dc0050a600e81),
                                        UINT64_C(0x4005248051600240)}) {
                TestDuck(from, to, direct, mask);
            }
        }
    }
    TestDuckFixtures();
    std::puts("led_move_path passed");
    return 0;
}
