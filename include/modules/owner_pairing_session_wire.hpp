#pragma once

#include "fxc/pairing_wire.hpp"
#include "modules/ble_owner_pairing_protocol.hpp"

namespace modules::owner_pairing_session_wire {

inline constexpr uint8_t ORDERED_OPCODE = 27U;
inline constexpr uint8_t STATUS_CODE = 40U;
inline constexpr uint8_t IDENTITY_LOW_CODE = 41U;
inline constexpr uint8_t IDENTITY_HIGH_CODE = 42U;
inline constexpr size_t IDENTITY_HALF_BYTES = 8U;
inline constexpr uint8_t EITHER_END = 2U;
using Reason = ble_owner_pairing::Reason;
using Codec = fxc::PairingWire<Reason, EITHER_END>;
inline constexpr uint8_t VERSION = Codec::VERSION;
inline constexpr size_t COMMAND_BYTES = Codec::COMMAND_BYTES;
inline constexpr size_t STATUS_BYTES = Codec::STATUS_BYTES;
using Action = Codec::Action;
using State = Codec::State;
using Flag = Codec::Flag;
using Command = Codec::Command;
using Status = Codec::Status;
inline constexpr auto OwnerRetained = Codec::OwnerRetained;
inline constexpr auto ConnectionOwnerReady = Codec::ConnectionOwnerReady;
inline constexpr auto IdentityDurable = Codec::IdentityDurable;
inline constexpr auto CanAddPhone = Codec::CanAddPhone;
inline constexpr auto NativeBondAllowed = Codec::NativeBondAllowed;

inline bool DecodeCommand(const uint8_t* bytes, size_t size, Command& out) {
    return Codec::DecodeCommand(bytes, size, out);
}

inline bool ValidStatus(const Status& status) { return Codec::ValidStatus(status); }

inline bool DecodeStatus(const uint8_t* bytes, size_t size, Status& out) {
    return Codec::DecodeStatus(bytes, size, out);
}

inline bool EncodeStatus(const Status& status, uint8_t* bytes, size_t size) {
    return Codec::EncodeStatus(status, bytes, size);
}

} // namespace modules::owner_pairing_session_wire
