// SPDX-License-Identifier: MPL-2.0
// Copyright (c) Foxie Products, LLC
#pragma once

namespace fxc {

template <typename Profile>
void OwnerPairingController<Profile>::Boot(Record record,
                                       BondInventory bonds) {
    if (m_receipt != 0U) {
        const Phase pending = m_phase == Phase::AwaitReceiptRelease
            ? m_releasePhase : m_phase;
        if (!bonds.available ||
            (pending == Phase::SavingOwner && bonds.count !=
                (m_adding ? m_addBaseline.saved.count + 1U : 1U)) ||
            (pending == Phase::SavingAbsent && (bonds.count != 0U || bonds.remoteMetadataPresent))) {
            // Release the accepted receipt exactly once, but do not turn its
            // success into live authority after custody evidence was lost.
            m_custodyRecheckRequired = true;
            m_ownership = Ownership::RecoveryRequired;
            m_authenticated = false;
            m_linkPresent = false;
        }
        m_reason = Reason::StorageFailed;
        if (m_phase != Phase::AwaitReceiptRelease) {
            m_releasePhase = m_phase;
            m_releaseOutcome = m_persistence.GetOutcome(m_receipt);
        }
        m_phase = Phase::AwaitReceiptRelease;
        ClearEffect();
        return;
    }
    m_operation = Operation::None;
    m_phase = Phase::Idle;
    m_reason = Reason::None;
    m_pairFailureReason = Reason::None;
    m_effect = {};
    m_receipt = 0;
    m_session = 0;
    m_connection = 0;
    m_epoch = 0;
    m_end = 0;
    m_savedCount = 0U;
    m_adding = false;
    m_addRollback = false;
    m_addBaseline = {};
    m_authenticated = false;
    m_linkPresent = false;
    m_successAwaitingAck = false;
    m_custodyRecheckRequired = false;
    m_failedSavePhase = Phase::Idle;
    m_releasePhase = Phase::Idle;
    m_releaseOutcome = PersistenceOutcome::Unknown;

    if (!bonds.available) {
        FailRecovery(Reason::StorageFailed);
        return;
    }
    if (record == Record::Absent && bonds.count == 0U && !bonds.remoteMetadataPresent) {
        m_ownership = Ownership::Unpaired;
        return;
    }
    if (record == Record::Absent) {
        m_ownership = Ownership::RecoveryRequired;
        m_operation = Operation::OrphanCleanup;
        (void)BeginSave(Record::Clearing, Phase::SavingTombstone);
        return;
    }
    if (record == Record::Active && bonds.count >= 1U && bonds.count <= MaxPeers) {
        m_ownership = Ownership::Owned;
        m_savedCount = bonds.count;
        return;
    }
    if (record == Record::Adding && bonds.count >= 1U && bonds.count <= MaxPeers) {
        m_addBaseline = m_persistence.AddingBaseline();
        if (!m_addBaseline.Valid()) { FailRecovery(Reason::StorageFailed); return; }
        m_adding = m_addRollback = true;
        m_savedCount = m_addBaseline.saved.count;
        m_ownership = Ownership::RecoveryRequired;
        m_operation = Operation::Pair;
        m_phase = Phase::AwaitQuiesce;
        Emit(EffectType::QuiesceAndRejectWork);
        return;
    }
    if (record == Record::Clearing) {
        m_ownership = Ownership::RecoveryRequired;
        m_operation = Operation::Unpair;
        m_phase = Phase::AwaitQuiesce;
        Emit(EffectType::QuiesceAndRejectWork);
        return;
    }
    FailRecovery(Reason::StorageFailed);
}

template <typename Profile>
bool OwnerPairingController<Profile>::Pairable() const {
    return m_ownership == Ownership::Unpaired &&
           m_operation == Operation::None && m_phase == Phase::Idle;
}

template <typename Profile>
bool OwnerPairingController<Profile>::ArmPair(uint16_t session,
                                          uint16_t connection,
                                          uint32_t epoch,
                                          uint8_t physicalEnd,
                                          const AddBaselineType& baseline) {
    const bool adding = m_ownership == Ownership::Owned && m_operation == Operation::None &&
        m_phase == Phase::Idle && !m_authenticated && baseline.Valid() &&
        baseline.saved.count == m_savedCount;
    if ((!Pairable() && !adding) || session == 0U || epoch == 0U ||
        physicalEnd > EitherEnd ||
        (m_linkPresent &&
         (connection != m_connection || epoch != m_epoch))) return false;
    m_operation = Operation::Pair;
    m_phase = Phase::Armed;
    m_reason = Reason::None;
    m_pairFailureReason = Reason::None;
    m_session = session;
    m_connection = connection;
    m_epoch = epoch;
    m_end = physicalEnd;
    m_linkPresent = true;
    m_adding = adding;
    m_addRollback = false;
    m_addBaseline = adding ? baseline : AddBaselineType{};
    return true;
}

template <typename Profile>
bool OwnerPairingController<Profile>::PairAddressMatches(
    uint16_t session, uint16_t connection, uint32_t epoch, uint8_t end) const {
    return session != 0U && session == m_session &&
           connection == m_connection && epoch == m_epoch && end == m_end;
}

template <typename Profile>
bool OwnerPairingController<Profile>::CancelPair(
    uint16_t session, uint16_t connection, uint32_t epoch, Reason reason) {
    if (m_operation != Operation::Pair || m_phase != Phase::Armed ||
        !PairAddressMatches(session, connection, epoch, m_end) ||
        (reason != Reason::None && reason != Reason::Timeout)) {
        return false;
    }
    m_operation = Operation::None;
    m_phase = Phase::Idle;
    m_reason = reason;
    m_session = 0U;
    m_adding = false;
    m_addBaseline = {};
    ClearEffect();
    return true;
}

template <typename Profile>
bool OwnerPairingController<Profile>::ConfirmPair(uint16_t session,
                                              uint16_t connection,
                                              uint32_t epoch,
                                              uint8_t physicalEnd) {
    if (m_operation != Operation::Pair || m_phase != Phase::Armed || physicalEnd >= EitherEnd ||
        !PairAddressMatches(session, connection, epoch, m_end) ||
        (m_end != EitherEnd && physicalEnd != m_end)) {
        return false;
    }
    m_end = physicalEnd;
    if (m_adding) return BeginAddingJournal(AddJournalPurpose::Consent);
    m_phase = Phase::AwaitSecurity;
    Emit(EffectType::RequestSecurity);
    return true;
}

template <typename Profile>
bool OwnerPairingController<Profile>::ArmUnpair(uint16_t session,
                                            uint8_t physicalEnd) {
    if (m_ownership != Ownership::Owned || m_operation != Operation::None ||
        m_phase != Phase::Idle || session == 0U || physicalEnd >= EitherEnd) {
        return false;
    }
    m_operation = Operation::Unpair;
    m_phase = Phase::Armed;
    m_reason = Reason::None;
    m_session = session;
    m_end = physicalEnd;
    return true;
}

template <typename Profile>
bool OwnerPairingController<Profile>::CancelUnpair(uint16_t session,
                                               uint8_t physicalEnd) {
    if (m_operation != Operation::Unpair || m_phase != Phase::Armed ||
        session == 0U || session != m_session || physicalEnd != m_end) {
        return false;
    }
    m_operation = Operation::None;
    m_phase = Phase::Idle;
    m_reason = Reason::None;
    m_session = 0U;
    ClearEffect();
    return true;
}

template <typename Profile>
bool OwnerPairingController<Profile>::ConfirmUnpair(uint16_t session,
                                                uint8_t physicalEnd) {
    if (m_operation != Operation::Unpair || m_phase != Phase::Armed ||
        session == 0U || session != m_session || physicalEnd != m_end) {
        return false;
    }
    return BeginSave(Record::Clearing, Phase::SavingTombstone);
}

template <typename Profile>
bool OwnerPairingController<Profile>::RegisterAuthenticatedOwnerConnection(
    uint16_t connection, uint32_t epoch, ConnectionSecurity security) {
    if (m_ownership != Ownership::Owned || m_operation != Operation::None ||
        m_phase != Phase::Idle || epoch == 0U || !security.IsSavedOwner() ||
        security.bonds.count != m_savedCount ||
        (m_linkPresent &&
         (connection != m_connection || epoch != m_epoch))) {
        return false;
    }
    m_connection = connection;
    m_epoch = epoch;
    m_linkPresent = true;
    m_authenticated = true;
    return true;
}

template <typename Profile>
typename OwnerPairingController<Profile>::AckResult
OwnerPairingController<Profile>::AcknowledgeSecurity(
    uint32_t token, uint16_t session, uint16_t connection, uint32_t epoch, uint8_t physicalEnd,
    ConnectionSecurity security) {
    if (m_operation != Operation::Pair || m_phase != Phase::AwaitSecurity ||
        m_effect.type != EffectType::RequestSecurity ||
        m_effect.token != token ||
        !PairAddressMatches(session, connection, epoch, physicalEnd)) {
        return AckResult::Stale;
    }
    ClearEffect();
    const bool exactCustody = m_adding
        ? security.bonds.count == m_addBaseline.saved.count + 1U &&
          security.bonds.identities.count == security.bonds.count &&
          security.bonds.identities.ContainsAll(m_addBaseline.saved)
        : security.bonds.count == 1U;
    if (!security.IsSavedOwner() || !exactCustody) {
        m_reason = security.bonds.available ? Reason::SecurityFailed : Reason::StorageFailed;
        // A failed native write can have reached NVS before the SDK restores
        // its old RAM count/flags. Zero RAM custody is not durable rollback.
        if (m_adding || !security.nativeSucceeded || !security.bonds.available ||
            security.bonded || security.bonds.count != 0U) {
            (void)BeginSave(Record::Clearing, Phase::SavingTombstone);
        } else {
            FinishPairFailure(m_reason);
        }
        return AckResult::AcceptedFailure;
    }
    return BeginSave(Record::Active, Phase::SavingOwner)
               ? AckResult::AcceptedSuccess : AckResult::AcceptedFailure;
}

template <typename Profile>
typename OwnerPairingController<Profile>::AckResult
OwnerPairingController<Profile>::AcknowledgeQuiesce(uint32_t token, bool success) {
    if (m_operation == Operation::None || m_phase != Phase::AwaitQuiesce ||
        m_effect.type != EffectType::QuiesceAndRejectWork || m_effect.token != token) {
        return AckResult::Stale;
    }
    ClearEffect();
    if (!success) {
        FailRecovery(Reason::Busy);
        return AckResult::AcceptedFailure;
    }
    m_phase = Phase::AwaitBondDelete;
    Emit(m_adding ? EffectType::RollbackAddedPeers : EffectType::DeleteAllBonds);
    return AckResult::AcceptedSuccess;
}

template <typename Profile>
typename OwnerPairingController<Profile>::AckResult
OwnerPairingController<Profile>::AcknowledgeBondDelete(uint32_t token, bool success) {
    if (m_phase != Phase::AwaitBondDelete ||
        m_effect.type != (m_adding ? EffectType::RollbackAddedPeers : EffectType::DeleteAllBonds) ||
        m_effect.token != token) {
        return AckResult::Stale;
    }
    ClearEffect();
    if (!success) {
        FailRecovery(Reason::BondDeleteFailed);
        return AckResult::AcceptedFailure;
    }
    return BeginSave(m_adding ? Record::Active : Record::Absent,
                     m_adding ? Phase::SavingAddRestored : Phase::SavingAbsent)
               ? AckResult::AcceptedSuccess : AckResult::AcceptedFailure;
}

template <typename Profile>
typename OwnerPairingController<Profile>::AckResult
OwnerPairingController<Profile>::AcknowledgeSuccess(uint32_t token) {
    if (!m_successAwaitingAck ||
        (m_effect.type != EffectType::PairSucceeded &&
         m_effect.type != EffectType::UnpairSucceeded) || m_effect.token != token) {
        return AckResult::Stale;
    }
    const bool wasUnpair = m_operation == Operation::Unpair;
    m_successAwaitingAck = false;
    ClearEffect();
    if (wasUnpair && m_authenticated) {
        m_phase = Phase::AwaitDisconnect;
        Emit(EffectType::Disconnect);
    } else {
        m_operation = Operation::None;
        m_phase = Phase::Idle;
        m_adding = false;
        m_addBaseline = {};
    }
    return AckResult::AcceptedSuccess;
}

template <typename Profile>
typename OwnerPairingController<Profile>::AckResult
OwnerPairingController<Profile>::AcknowledgeDisconnect(uint32_t token, bool success) {
    if (m_phase != Phase::AwaitDisconnect ||
        m_effect.type != EffectType::Disconnect || m_effect.token != token) {
        return AckResult::Stale;
    }
    ClearEffect();
    if (!success) {
        FailRecovery(Reason::WrongConnection);
        return AckResult::AcceptedFailure;
    }
    m_authenticated = false;
    m_linkPresent = false;
    m_operation = Operation::None;
    m_phase = Phase::Idle;
    return AckResult::AcceptedSuccess;
}

template <typename Profile>
void OwnerPairingController<Profile>::Disconnect(uint16_t connection,
                                             uint32_t epoch) {
    const bool matchingLiveLink =
        m_linkPresent && connection == m_connection && epoch == m_epoch;
    if (!matchingLiveLink) return;
    m_authenticated = false;
    m_linkPresent = false;
    if (m_operation == Operation::Pair && m_phase == Phase::Armed) {
        // Before consent there are no native writes to roll back. Retire the
        // Add baseline too, so a later explicit Unpair keeps its all-peer path.
        (void)CancelPair(m_session, connection, epoch);
        return;
    }
    if (m_operation == Operation::Pair &&
        m_phase == Phase::AwaitSecurity) {
        // The disconnect races bond creation: absence of a security callback
        // cannot prove that the stack created no bond. Invalidate the security
        // token and delete any possible bond before making the board pairable.
        m_reason = Reason::SecurityFailed;
        (void)BeginSave(Record::Clearing, Phase::SavingTombstone);
        return;
    }
    // An armed Unpair belongs to the board's local confirmation context.
    // Retiring a phone link must not cancel that offline-capable gesture.
}

template <typename Profile>
bool OwnerPairingController<Profile>::RetryBondDelete() {
    if (m_custodyRecheckRequired || m_phase != Phase::Failed ||
        m_reason != Reason::BondDeleteFailed) return false;
    m_reason = Reason::None;
    m_phase = Phase::AwaitBondDelete;
    Emit(m_adding ? EffectType::RollbackAddedPeers : EffectType::DeleteAllBonds);
    return true;
}

template <typename Profile>
bool OwnerPairingController<Profile>::RetryFinalSave() {
    if (m_custodyRecheckRequired || m_phase != Phase::Failed || m_operation == Operation::None ||
        m_reason != Reason::StorageFailed ||
        m_failedSavePhase != (m_adding ? Phase::SavingAddRestored : Phase::SavingAbsent)) return false;
    m_reason = Reason::None;
    return BeginSave(m_adding ? Record::Active : Record::Absent,
                     m_adding ? Phase::SavingAddRestored : Phase::SavingAbsent);
}

template <typename Profile>
bool OwnerPairingController<Profile>::RetryQuiesce() {
    if (m_custodyRecheckRequired || m_phase != Phase::Failed || m_operation == Operation::None ||
        m_reason != Reason::Busy) return false;
    m_reason = Reason::None;
    m_phase = Phase::AwaitQuiesce;
    Emit(EffectType::QuiesceAndRejectWork);
    return true;
}

template <typename Profile>
bool OwnerPairingController<Profile>::RetryClearingSave() {
    if (m_custodyRecheckRequired || m_phase != Phase::Failed || m_operation == Operation::None ||
        m_reason != Reason::StorageFailed ||
        m_failedSavePhase != Phase::SavingTombstone) return false;
    m_reason = Reason::None;
    return BeginSave(Record::Clearing, Phase::SavingTombstone);
}

template <typename Profile>
void OwnerPairingController<Profile>::Emit(EffectType type) {
    ++m_nextEffectToken;
    if (m_nextEffectToken == 0U) ++m_nextEffectToken;
    m_effect = {type, m_session, m_connection, m_epoch, m_end,
                m_nextEffectToken};
}

template <typename Profile>
void OwnerPairingController<Profile>::ClearEffect() { m_effect = {}; }

template <typename Profile>
void OwnerPairingController<Profile>::FinishPairFailure(Reason reason) {
    m_ownership = Ownership::Unpaired;
    m_operation = Operation::None;
    m_phase = Phase::Idle;
    m_reason = reason;
    m_authenticated = false;
    m_linkPresent = false;
    ClearEffect();
}

template <typename Profile>
void OwnerPairingController<Profile>::FailRecovery(Reason reason) {
    m_ownership = Ownership::RecoveryRequired;
    m_phase = Phase::Failed;
    m_reason = reason;
    ClearEffect();
}

template <typename Profile>
bool OwnerPairingController<Profile>::BeginAddingJournal(AddJournalPurpose purpose) {
    ClearEffect();
    m_addRollback = purpose == AddJournalPurpose::Rollback;
    if (m_addRollback && m_pairFailureReason == Reason::None) m_pairFailureReason = m_reason;
    Receipt receipt = 0U;
    if (!m_adding || !m_addBaseline.Valid() ||
        !m_persistence.SaveAddingJournal(m_addBaseline, receipt) || receipt == 0U) {
        m_failedSavePhase = Phase::SavingAddJournal;
        FailRecovery(Reason::StorageFailed);
        return false;
    }
    m_receipt = receipt;
    m_phase = Phase::SavingAddJournal;
    return true;
}

template <typename Profile>
void OwnerPairingController<Profile>::CompleteAddPersistence(
    Phase completed, PersistenceOutcome outcome) {
    if (outcome != PersistenceOutcome::Saved) {
        m_reason = Reason::StorageFailed;
        if (completed == Phase::SavingOwner) {
            (void)BeginAddingJournal(AddJournalPurpose::Rollback);
        } else {
            m_failedSavePhase = completed;
            FailRecovery(Reason::StorageFailed);
        }
        return;
    }
    if (completed == Phase::SavingAddJournal) {
        if (m_addRollback || !m_linkPresent) {
            m_ownership = Ownership::RecoveryRequired;
            m_phase = Phase::AwaitQuiesce;
            Emit(EffectType::QuiesceAndRejectWork);
        } else {
            // The exact tracked journal is durable and released before native
            // pairing can write any key or RPA metadata for this connection.
            m_phase = Phase::AwaitSecurity;
            Emit(EffectType::RequestSecurity);
        }
    } else if (completed == Phase::SavingOwner) {
        if (!m_linkPresent) {
            m_reason = Reason::SecurityFailed;
            (void)BeginAddingJournal(AddJournalPurpose::Rollback);
            return;
        }
        m_savedCount = m_addBaseline.saved.count + 1U;
        m_ownership = Ownership::Owned;
        m_authenticated = true;
        m_reason = Reason::None;
        m_successAwaitingAck = true;
        Emit(EffectType::PairSucceeded);
    } else if (completed == Phase::SavingAddRestored) {
        m_savedCount = m_addBaseline.saved.count;
        m_ownership = Ownership::Owned;
        m_operation = Operation::None;
        m_phase = Phase::Idle;
        m_reason = m_pairFailureReason;
        m_authenticated = false;
        m_linkPresent = false;
        m_adding = false;
        m_addRollback = false;
        m_addBaseline = {};
        ClearEffect();
    } else {
        FailRecovery(Reason::StorageFailed);
    }
}

template <typename Profile>
bool OwnerPairingController<Profile>::BeginSave(Record record,
                                             Phase phase) {
    if (m_adding && record == Record::Clearing)
        return BeginAddingJournal(AddJournalPurpose::Rollback);
    ClearEffect();
    if (m_operation == Operation::Pair && phase == Phase::SavingTombstone &&
        m_pairFailureReason == Reason::None) m_pairFailureReason = m_reason;
    Receipt receipt = 0;
    if (!m_persistence.SaveOwnerRecord(record, receipt) || receipt == 0U) {
        if (m_operation == Operation::Pair && phase == Phase::SavingOwner) {
            m_reason = Reason::StorageFailed;
            (void)BeginSave(Record::Clearing, Phase::SavingTombstone);
            return false;
        } else {
            m_failedSavePhase = phase;
            FailRecovery(Reason::StorageFailed);
        }
        return false;
    }
    m_receipt = receipt;
    m_phase = phase;
    return true;
}

template <typename Profile>
void OwnerPairingController<Profile>::PollPersistence() {
    if (m_receipt == 0U) return;
    if (m_phase == Phase::AwaitReceiptRelease) {
        (void)RetryReceiptRelease();
        return;
    }
    const auto outcome = m_persistence.GetOutcome(m_receipt);
    if (outcome == PersistenceOutcome::Pending) return;
    const Phase completed = m_phase;
    if (!m_persistence.Release(m_receipt)) {
        m_releasePhase = completed;
        m_releaseOutcome = outcome;
        m_phase = Phase::AwaitReceiptRelease;
        m_reason = Reason::StorageFailed;
        ClearEffect();
        return;
    }
    m_receipt = 0;
    CompletePersistence(completed, outcome);
}

template <typename Profile>
void OwnerPairingController<Profile>::CompletePersistence(
    Phase completed, PersistenceOutcome outcome) {
    if (m_custodyRecheckRequired) {
        // A fresh Boot with the durable record and checked inventory must
        // reconcile this result after the retained receipt has been released.
        FailRecovery(Reason::StorageFailed);
        return;
    }
    if (m_adding) { CompleteAddPersistence(completed, outcome); return; }
    if (outcome == PersistenceOutcome::Unknown ||
        outcome == PersistenceOutcome::Failed) {
        if (completed == Phase::SavingOwner) {
            m_reason = Reason::StorageFailed;
            (void)BeginSave(Record::Clearing, Phase::SavingTombstone);
        } else {
            m_failedSavePhase = completed;
            FailRecovery(Reason::StorageFailed);
        }
        return;
    }
    if (completed == Phase::SavingOwner) {
        if (!m_linkPresent) {
            m_reason = Reason::SecurityFailed;
            (void)BeginSave(Record::Clearing, Phase::SavingTombstone);
            return;
        }
        m_ownership = Ownership::Owned;
        m_savedCount = 1U;
        m_reason = Reason::None;
        m_authenticated = m_linkPresent;
        m_successAwaitingAck = true;
        Emit(EffectType::PairSucceeded);
    } else if (completed == Phase::SavingTombstone) {
        m_ownership = Ownership::RecoveryRequired;
        if (m_operation != Operation::Pair) m_reason = Reason::None;
        m_phase = Phase::AwaitQuiesce;
        Emit(EffectType::QuiesceAndRejectWork);
    } else if (completed == Phase::SavingAbsent) {
        if (m_operation == Operation::Pair) {
            FinishPairFailure(m_pairFailureReason == Reason::None
                                  ? m_reason : m_pairFailureReason);
            return;
        }
        m_ownership = Ownership::Unpaired;
        m_savedCount = 0U;
        m_reason = Reason::None;
        if (m_operation == Operation::OrphanCleanup) {
            m_operation = Operation::None;
            m_phase = Phase::Idle;
            return;
        }
        m_successAwaitingAck = true;
        Emit(EffectType::UnpairSucceeded);
    }
}

template <typename Profile>
bool OwnerPairingController<Profile>::RetryReceiptRelease() {
    if (m_phase != Phase::AwaitReceiptRelease || m_receipt == 0U) return false;
    const auto currentOutcome = m_persistence.GetOutcome(m_receipt);
    if (currentOutcome == PersistenceOutcome::Pending) return false;
    m_releaseOutcome = currentOutcome;
    if (!m_persistence.Release(m_receipt)) return false;
    m_receipt = 0;
    const Phase completed = m_releasePhase;
    const auto outcome = m_releaseOutcome;
    m_releasePhase = Phase::Idle;
    m_releaseOutcome = PersistenceOutcome::Unknown;
    CompletePersistence(completed, outcome);
    return true;
}

} // namespace fxc
