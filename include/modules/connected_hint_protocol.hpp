#pragma once

#include <cstddef>
#include <cstdint>

#include "foxie_embedded/byte_order.hpp"

namespace modules::connected_hint_wire {

// Optional domain on the existing authenticated connection session. Version,
// capability masks and GATT handles of that transport remain unchanged.
inline constexpr uint8_t VERSION = 1U;
inline constexpr uint8_t PROGRESSIVE_VERSION = 2U;
inline constexpr uint8_t ACCEPTANCE_STATE_CODE = 49U;
inline constexpr uint8_t PROGRESSIVE_CAPABILITY_STATE_CODE = 50U;
inline constexpr uint8_t ORDERED_OPCODE = 30U;
inline constexpr uint8_t REVERSE_OBJECT_CODE = 0x47U;
inline constexpr uint8_t CAPABILITY_STATE_CODE = 48U;
inline constexpr size_t REQUEST_HEADER_BYTES = 31U;
inline constexpr size_t MAX_FEN_BYTES = 127U;
inline constexpr size_t MAX_PREFIX_MOVES = 16U;
inline constexpr size_t MAX_OBJECT_BYTES = REQUEST_HEADER_BYTES + MAX_FEN_BYTES + 2U * MAX_PREFIX_MOVES;
inline constexpr uint8_t REQUEST_KIND = 1U;
inline constexpr uint8_t CANCEL_KIND = 2U;
inline constexpr uint8_t POSITION_KIND = 3U;

enum class Action : uint8_t { Disable, Ready, Result, Decline, ReadyV2, HintUpdate, HintFinal, CpuRoot, SubscribePositions };
enum class SearchEvent : uint8_t {
    Idle, Requested, Offered, Received, Accepted, Changed, TimedOut, LocalWon,
    Disconnected, PeerDeclined, PacketTooSmall, InvalidMove, InvalidAction, QueueRejected, FloorSelected, PhoneMetFloor
};

inline bool IsDecision(Action action) {
    return action == Action::Result || action == Action::HintUpdate || action == Action::HintFinal ||
           action == Action::CpuRoot;
}
struct Command {
    Action action = Action::Disable;
    uint32_t requestId = 0U;
    uint8_t from = 0xffU;
    uint8_t to = 0xffU;
    uint8_t promotion = 0U;
    uint8_t duckDestination = 0xffU;
    uint8_t completedDepth = 0U;
    bool fullRoot = false;
};

inline bool DecodeCommand(const uint8_t* bytes, const size_t size, Command& out) {
    if (bytes == nullptr || size < 2U || bytes[0U] != VERSION || bytes[1U] > static_cast<uint8_t>(Action::SubscribePositions))
        return false;
    Command result{};
    result.action = static_cast<Action>(bytes[1U]);
    const size_t expected = IsDecision(result.action) ? 10U :
        result.action == Action::Decline ? 6U : 2U;
    if (size != expected) return false;
    if (size >= 6U) {
        result.requestId = fxe::ReadU32LE(bytes + 2U);
        if (result.requestId == 0U) return false;
    }
    if (IsDecision(result.action)) {
        // Square/promotion/variant legality belongs to the captured request's
        // game owner, including placement-only Duck results with absent moves.
        result.from = bytes[6U];
        result.to = bytes[7U];
        result.promotion = bytes[8U];
        result.duckDestination = bytes[9U];
        if (result.action == Action::CpuRoot) {
            result.completedDepth = (result.from >> 6U) | ((result.to >> 6U) << 2U);
            result.fullRoot = (result.promotion & 0x80U) != 0U;
            result.from &= 63U; result.to &= 63U; result.promotion &= 0x7fU;
            if (result.completedDepth == 0U) return false;
        }
    }
    out = result;
    return true;
}

inline bool ObjectIdentity(const uint8_t* bytes, const size_t size,
                           uint32_t& requestId, uint8_t& kind) {
    if (bytes == nullptr || size < 6U || size > MAX_OBJECT_BYTES ||
        (bytes[0U] != VERSION && bytes[0U] != PROGRESSIVE_VERSION) || fxe::ReadU32LE(bytes + 2U) == 0U) return false;
    if (bytes[1U] == CANCEL_KIND) {
        if (size != 6U) return false;
    } else if (bytes[1U] == REQUEST_KIND || bytes[1U] == POSITION_KIND) {
        if (bytes[1U] == POSITION_KIND &&
            (bytes[0U] != PROGRESSIVE_VERSION || size < REQUEST_HEADER_BYTES ||
             (bytes[6U] != 1U && bytes[6U] != 3U))) return false;
        if (size < REQUEST_HEADER_BYTES || bytes[29U] > MAX_PREFIX_MOVES ||
            bytes[30U] == 0U || bytes[30U] > MAX_FEN_BYTES ||
            size != REQUEST_HEADER_BYTES + bytes[30U] + 2U * bytes[29U]) return false;
        for (size_t index = 0U; index < bytes[30U]; ++index)
            if (bytes[REQUEST_HEADER_BYTES + index] < 0x20U ||
                bytes[REQUEST_HEADER_BYTES + index] > 0x7eU) return false;
    } else return false;
    requestId = fxe::ReadU32LE(bytes + 2U);
    kind = bytes[1U];
    return true;
}

} // namespace modules::connected_hint_wire
