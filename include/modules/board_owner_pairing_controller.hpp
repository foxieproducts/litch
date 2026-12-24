#pragma once

#include "fxc/owner_pairing.hpp"
#include "modules/board_owner_persistence.hpp"
#include "modules/owner_pairing_session_wire.hpp"

namespace modules {

// Litch supplies the three-peer journal, native platform identities and
// physical input range. The runtime alone performs effects on the device.
struct BoardOwnerPairingProfile final {
    using ProtocolState = ble_owner_pairing::PairingState;
    using Reason = ble_owner_pairing::Reason;
    using Record = BoardOwnerRecord;
    using Persistence = BoardOwnerPersistence;
    using PeerSet = BoardOwnerPeerSet;
    using AddBaseline = BoardOwnerAddBaseline;
    static constexpr uint8_t MaxPeers = MAX_SAVED_PHONES;
    static constexpr uint8_t EitherEnd = owner_pairing_session_wire::EITHER_END;
};

class BoardOwnerPairingController final
    : public fxc::OwnerPairingController<BoardOwnerPairingProfile> {
  public:
    using OwnerPairingController::OwnerPairingController;
    uint8_t SavedPhoneCount() const { return SavedPeerCount(); }
    const BoardOwnerAddBaseline& AddBaseline() const { return AddBaselineValue(); }
};

} // namespace modules
