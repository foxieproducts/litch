#pragma once

#include <array>
#include <cstdint>

namespace modules::led_move_path {

enum class Kind : uint8_t { Line, Knight, Duck };

struct Path {
    std::array<uint8_t, 64> squares{};
    uint8_t count = 0;
};

// Includes both endpoints. Invalid coordinates, unsupported vectors and
// zero-length moves have count zero. Blockers affect only intermediate cells.
Path Build(uint8_t from, uint8_t to, Kind kind, uint64_t occupiedOrProtected);

} // namespace modules::led_move_path
