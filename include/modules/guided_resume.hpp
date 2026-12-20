#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include "modules/game_history_protocol.hpp"
namespace modules::guided_resume {
inline constexpr uint8_t OBJECT_OPCODE = 0x46, ORDERED_OPCODE = 29, STATE_CODE = 47;
inline constexpr size_t REQUEST_BYTES = 85;
inline constexpr const char* HOLD_KEY = "GAME_GUIDED_HOLD_V1";
inline constexpr const char* BRANCH_KEY = "GAME_BRANCH_ROOT_V1";
enum class Phase : uint8_t { Idle, Prepared, Setup, Committed, Reconcile, Craft, Saving };
enum class Reason : uint8_t {
    None,
    Invalid,
    Busy,
    Stale,
    ArchiveRequired,
    Storage,
    Mismatch,
    IdentityRequired,
    Unsupported
};
enum class Operation : uint8_t { Probe, Begin, Commit, Cancel, Craft, Return, ConfirmReturn, DiscardHeldGame };
inline constexpr uint8_t DISCARD_AT_CURRENT_PLACEMENT = 2U;
inline constexpr uint8_t PROBE_GUIDED_CRAFT_CLEAR = 4U;
inline bool ValidCommand(uint8_t operation, uint8_t flags) {
    if (operation > static_cast<uint8_t>(Operation::DiscardHeldGame)) return false;
    const auto op = static_cast<Operation>(operation);
    if (op == Operation::DiscardHeldGame) return flags <= (DISCARD_AT_CURRENT_PLACEMENT | 1U);
    if (op == Operation::Probe && (flags == DISCARD_AT_CURRENT_PLACEMENT || flags == PROBE_GUIDED_CRAFT_CLEAR))
        return true;
    if (flags > 1U) return false;
    return flags == 0 || op == Operation::Probe || op == Operation::Begin ||
           op == Operation::Commit || op == Operation::ConfirmReturn;
}
struct Request {
    game_history::Position position{};
    game_history::GameId baseGame{};
    uint64_t baseRevision = 0;
    uint32_t id = 0, whiteMs = 0, blackMs = 0;
    uint16_t sourcePly = 0;
    game_history::Variant variant = game_history::Variant::Classic;
    uint8_t timer = 0;
    bool balances = false;
};
bool SameRequest(const Request& left, const Request& right);
bool Decode(const uint8_t*, size_t, Request&);
uint64_t Occupancy(const game_history::Position&);
}  // namespace modules::guided_resume
