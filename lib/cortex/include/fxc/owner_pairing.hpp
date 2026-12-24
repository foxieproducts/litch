// SPDX-License-Identifier: MPL-2.0
// Copyright (c) Foxie Products, LLC
#pragma once

#include <cstdint>

namespace fxc {

// Profile supplies protocol/persistence data types and the product's physical
// input bounds. The controller itself owns only durable pairing transitions.
template <typename Profile> class OwnerPairingController {
public:
  using ProtocolState = typename Profile::ProtocolState;
  using Reason = typename Profile::Reason;
  using Record = typename Profile::Record;
  using Persistence = typename Profile::Persistence;
  using PeerSet = typename Profile::PeerSet;
  using AddBaselineType = typename Profile::AddBaseline;
  using PersistenceOutcome = typename Persistence::Outcome;
  using Receipt = typename Persistence::Receipt;
  static constexpr uint8_t MaxPeers = Profile::MaxPeers;
  static constexpr uint8_t EitherEnd = Profile::EitherEnd;

  enum class Ownership : uint8_t { Unpaired, Owned, RecoveryRequired };
  enum class Operation : uint8_t { None, Pair, Unpair, OrphanCleanup };
  enum class Phase : uint8_t {
    Idle,
    Armed,
    AwaitSecurity,
    SavingOwner,
    SavingTombstone,
    AwaitQuiesce,
    AwaitBondDelete,
    SavingAbsent,
    AwaitReceiptRelease,
    AwaitDisconnect,
    Failed,
    SavingAddJournal,
    SavingAddRestored,
  };
  enum class EffectType : uint8_t {
    None,
    RequestSecurity,
    QuiesceAndRejectWork,
    DeleteAllBonds,
    PairSucceeded,
    UnpairSucceeded,
    Disconnect,
    RollbackAddedPeers,
  };
  enum class AckResult : uint8_t { Stale, AcceptedSuccess, AcceptedFailure };

  struct Effect {
    EffectType type = EffectType::None;
    uint16_t session = 0U;
    uint16_t connection = 0U;
    uint32_t epoch = 0U;
    uint8_t physicalEnd = 0U;
    uint32_t token = 0U;
  };

  // Inventory is trusted only when the adapter reports a complete checked read.
  struct BondInventory {
    bool available = false;
    uint8_t count = 0U;
    PeerSet identities{};
    bool remoteMetadataPresent = false;
  };

  struct ConnectionSecurity {
    BondInventory bonds;
    bool nativeSucceeded = false;
    bool encrypted = false;
    bool bonded = false;
    bool peerMatches = false;

    bool IsSavedOwner() const {
      return nativeSucceeded && encrypted && bonded && peerMatches &&
             bonds.available && bonds.count >= 1U && bonds.count <= MaxPeers;
    }
  };

  explicit OwnerPairingController(Persistence &persistence)
      : m_persistence(persistence) {}

  void Boot(Record record, BondInventory bonds);
  bool ArmPair(uint16_t session, uint16_t connection, uint32_t epoch,
               uint8_t physicalEnd, const AddBaselineType &baseline = {});
  bool CancelPair(uint16_t session, uint16_t connection, uint32_t epoch,
                  Reason reason = Reason::None);
  bool ConfirmPair(uint16_t session, uint16_t connection, uint32_t epoch,
                   uint8_t physicalEnd);
  bool ArmUnpair(uint16_t session, uint8_t physicalEnd);
  bool CancelUnpair(uint16_t session, uint8_t physicalEnd);
  bool ConfirmUnpair(uint16_t session, uint8_t physicalEnd);
  bool RegisterAuthenticatedOwnerConnection(uint16_t connection, uint32_t epoch,
                                            ConnectionSecurity security);
  AckResult AcknowledgeSecurity(uint32_t token, uint16_t session,
                                uint16_t connection, uint32_t epoch,
                                uint8_t physicalEnd, ConnectionSecurity security);
  AckResult AcknowledgeQuiesce(uint32_t token, bool success);
  AckResult AcknowledgeBondDelete(uint32_t token, bool success);
  AckResult AcknowledgeDisconnect(uint32_t token, bool success);
  AckResult AcknowledgeSuccess(uint32_t token);
  void Disconnect(uint16_t connection, uint32_t epoch);
  void PollPersistence();

  bool RetryBondDelete();
  bool RetryClearingSave();
  bool RetryFinalSave();
  bool RetryQuiesce();
  bool RetryReceiptRelease();

  Ownership GetOwnership() const { return m_ownership; }
  Operation GetOperation() const { return m_operation; }
  Phase GetPhase() const { return m_phase; }
  Reason GetReason() const { return m_reason; }
  bool Pairable() const;
  bool IsAdding() const { return m_adding; }
  uint8_t SavedPeerCount() const { return m_savedCount; }
  const AddBaselineType &AddBaselineValue() const { return m_addBaseline; }
  bool HasAuthenticatedOwnerConnection() const { return m_authenticated; }
  Effect PendingEffect() const { return m_effect; }

private:
  enum class AddJournalPurpose : uint8_t { Consent, Rollback };

  bool PairAddressMatches(uint16_t session, uint16_t connection, uint32_t epoch,
                          uint8_t end) const;
  bool BeginSave(Record record, Phase phase);
  bool BeginAddingJournal(AddJournalPurpose purpose);
  void CompleteAddPersistence(Phase completed, PersistenceOutcome outcome);
  void Emit(EffectType type);
  void ClearEffect();
  void CompletePersistence(Phase completed, PersistenceOutcome outcome);
  void FinishPairFailure(Reason reason);
  void FailRecovery(Reason reason);

  Persistence &m_persistence;
  Ownership m_ownership = Ownership::RecoveryRequired;
  Operation m_operation = Operation::None;
  Phase m_phase = Phase::Idle;
  Reason m_reason = Reason::None;
  Reason m_pairFailureReason = Reason::None;
  Effect m_effect{};
  Receipt m_receipt = 0U;
  uint16_t m_session = 0U;
  uint16_t m_connection = 0U;
  uint32_t m_epoch = 0U;
  uint32_t m_nextEffectToken = 0U;
  uint8_t m_end = 0U;
  uint8_t m_savedCount = 0U;
  AddBaselineType m_addBaseline{};
  bool m_adding = false;
  bool m_addRollback = false;
  bool m_authenticated = false;
  bool m_linkPresent = false;
  bool m_successAwaitingAck = false;
  bool m_custodyRecheckRequired = false;
  Phase m_failedSavePhase = Phase::Idle;
  Phase m_releasePhase = Phase::Idle;
  PersistenceOutcome m_releaseOutcome = PersistenceOutcome::Unknown;
};

} // namespace fxc

#include "fxc/detail/owner_pairing_impl.hpp"
