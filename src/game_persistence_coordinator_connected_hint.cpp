#include "modules/game_persistence_coordinator.hpp"

#include <algorithm>
#include <cstring>
#include "foxie_embedded/checksum.hpp"
#include <litch_max/chess_notation.hpp>
#include <litch_max/duck_chess_rules.hpp>
#include "modules/assistance_preferences.hpp"
#include "modules/chess_strings.hpp"
#include "modules/game_persistence_coordinator_update_internal.hpp"

namespace modules {
using connected_hint_wire::SearchEvent;
namespace {
// Includes the native first root and a BLE round trip, measured from publication
// eligibility even when the receiver never grants transport resources.
constexpr uint32_t FIRST_PHONE_RESULT_MS = 850U;
void Put16(uint8_t* out, uint16_t value) {
    out[0] = static_cast<uint8_t>(value); out[1] = static_cast<uint8_t>(value >> 8U);
}
void Put32(uint8_t* out, uint32_t value) {
    for (uint8_t i = 0; i < 4; ++i) out[i] = static_cast<uint8_t>(value >> (8U * i));
}
bool CanonicalPromotion(uint8_t promotion) {
    return promotion == 0U || promotion == 'q' || promotion == 'r' ||
           promotion == 'b' || promotion == 'n';
}
// The current phone request carries the reversible clock, but not the prior
// Classic repetition keys or Duck's repeated-move exclusion. Keep this O(1):
// these checks run on update/receipt paths on the MCU.
bool ClassicHasUnrepresentedRepetitionContext(const uint8_t* const undoFields,
                                              const uint16_t fieldCount) {
    if (fieldCount == 0U) return false;
    if (undoFields == nullptr || fieldCount % UNDO_HISTORY_FIELDS_PER_MOVE != 0U) return true;
    const uint16_t last = static_cast<uint16_t>(fieldCount - UNDO_HISTORY_FIELDS_PER_MOVE);
    const char piece = static_cast<char>(undoFields[last + 1U]);
    if (piece != 'P' && piece != 'p' && undoFields[last + 2U] == 0U) return true;
    return false;
}
bool PhoneCanRepresentSearchContext(const ThinkConfig& config, const bool duck,
                                    const uint8_t* const undoFields,
                                    const uint16_t fieldCount) {
    return duck
        ? config.duckRepeatedFrom == 64U && config.duckRepeatedTo == 64U
        : !ClassicHasUnrepresentedRepetitionContext(undoFields, fieldCount);
}
}

void GamePersistenceCoordinator::SetConnectedHintAuthority(
    bool (*valid)(void*), void* context) {
    SetConnectedHintProvider(false);
    m_connectedAuthorityValid = valid;
    m_connectedAuthorityContext = context;
}

void GamePersistenceCoordinator::SetConnectedHintProvider(const bool ready, const uint8_t version,
                                                          const bool subscribePositions) {
    const uint8_t next = ready ? std::max(m_connectedProviderVersion, version) : 0U;
    const bool subscribed = next == connected_hint_wire::PROGRESSIVE_VERSION &&
        (m_connectedPositionsSubscribed || subscribePositions);
    if (next == m_connectedProviderVersion && subscribed == m_connectedPositionsSubscribed) {
        if (subscribePositions && subscribed && !m_connectedRefreshUsed && m_connectedAttempted &&
            !m_connectedRequestActive && m_connectedPurpose != 2U && !HasAcceptedConnectedHint() &&
            (m_connectedEvent == SearchEvent::TimedOut || m_connectedEvent == SearchEvent::PeerDeclined)) {
            m_connectedAttempted = false;
            m_connectedRefreshUsed = true;
        }
        return;
    }
    // An already advertised CPU or legacy Hint keeps its original ID, wire
    // version and reply contract. The subscription applies to future work.
    m_connectedOfferOnArrival = next != 0U;
    if (m_connectedProviderVersion == 0U) {
        m_connectedAttempted = false;
        m_connectedRefreshUsed = false;
    }
    if (!ready) {
        CancelConnectedHint(SearchEvent::Disconnected);
        // There is no receiver for a cancellation from the retired session.
        m_connectedCancelId = 0U;
        m_connectedManualHintPending = false;
    }
    m_connectedProviderVersion = next;
    m_connectedPositionsSubscribed = subscribed;
}

bool GamePersistenceCoordinator::ConnectedProviderReady() const {
    return m_connectedProviderVersion != 0U &&
           (m_connectedAuthorityValid == nullptr || m_connectedAuthorityValid(m_connectedAuthorityContext));
}

bool GamePersistenceCoordinator::DeferLocalSearch() const {
    // A request is admitted only after its context passes the representability
    // check in BeginConnectedHint. Keep this hot polling path constant-time.
    if (!m_connectedRequestActive || (!IsDuckGame() &&
        ClassicHasUnrepresentedRepetitionContext(m_undoHistoryFields, m_undoHistoryFieldCount)))
        return false;
    return m_connectedUpdateCount != 0U ||
        static_cast<uint32_t>(fxe::Millis() - m_connectedRequestAtMs) < FIRST_PHONE_RESULT_MS;
}

bool GamePersistenceCoordinator::ConnectedCpuFallbackDue(const uint32_t selectedLevel) const {
    return m_connectedAttempted && !m_connectedRequestActive && m_connectedPurpose == 2U &&
        m_connectedSelectedLevel == selectedLevel && !m_pendingCpuMoveUciValid &&
        m_connectedPositionRevision == m_stateMachine.GetChessInteractionModel().acknowledged.revision &&
        ConnectedHintFenMatches(m_cachedFen);
}

void GamePersistenceCoordinator::NoteConnectedEvent(SearchEvent event) {
    m_connectedEvent = event;
    m_connectedEventMs = static_cast<uint16_t>(
        std::min<uint32_t>(65535U, fxe::Millis() - m_connectedRequestAtMs));
}

const char* GamePersistenceCoordinator::ConnectedHintLastEvent() const {
    switch (m_connectedEvent) {
        case SearchEvent::Idle: return "idle";
        case SearchEvent::Requested: return "requested";
        case SearchEvent::Offered: return "offered";
        case SearchEvent::Received: return "received";
        case SearchEvent::Accepted: return "accepted";
        case SearchEvent::Changed: return "context_changed";
        case SearchEvent::TimedOut: return "timeout";
        case SearchEvent::LocalWon: return "local_selected";
        case SearchEvent::Disconnected: return "disconnected";
        case SearchEvent::PeerDeclined: return "peer_declined";
        case SearchEvent::PacketTooSmall: return "packet_too_small";
        case SearchEvent::InvalidMove: return "illegal_move";
        case SearchEvent::InvalidAction: return "invalid_action";
        case SearchEvent::QueueRejected: return "queue_rejected";
        case SearchEvent::FloorSelected: return "ponder_floor_selected";
        case SearchEvent::PhoneMetFloor: return "phone_met_floor";
    }
    return "idle";
}

void GamePersistenceCoordinator::CancelConnectedHint(SearchEvent reason) {
    if (m_connectedRequestActive) {
        if (reason == SearchEvent::Changed) {
            if (static_cast<uint32_t>(fxe::Millis() - m_connectedRequestAtMs) >= m_connectedBudgetMs)
                reason = SearchEvent::TimedOut;
            else if (m_connectedPurpose == 2U &&
                     (m_pendingCpuMoveUciValid || m_stateMachine.HasQueuedCpuMove()))
                reason = SearchEvent::LocalWon;
        }
        NoteConnectedEvent(reason);
        if (m_connectedPurpose == 2U && !m_vsCpuThinking) m_stateMachine.SetCpuThinkingActive(false);
        if (reason == SearchEvent::Changed &&
            !(m_connectedPhase == 2U ? IsConnectedDuckPlacementStable() : IsSearchStableIdle())) {
            // An uncommitted lift may return to the same root. Retry only after
            // the board settles and the previous cancellation was delivered.
            m_connectedAttempted = false;
            m_connectedOfferOnArrival = true;
        }
    }
    if (m_connectedRequestActive && m_connectedRequestSent) {
        m_connectedCancelId = m_connectedRequestId;
        m_connectedCancelVersion = m_connectedRequestBytes[0];
    }
    m_connectedRequestActive = false;
    m_connectedRequestSent = false;
    m_connectedResultPending = false;
    // Keep the immutable request identity for late display and duplicate suppression.
}

bool GamePersistenceCoordinator::HasAcceptedConnectedHint() const {
    if (!m_connectedHintAccepted || m_connectedPositionRevision !=
        m_stateMachine.GetChessInteractionModel().acknowledged.revision) return false;
    if (!IsDuckGame() &&
        ClassicHasUnrepresentedRepetitionContext(m_undoHistoryFields, m_undoHistoryFieldCount))
        return false;
    // Cache invalidation owns this marker. Reuse the existing exact position
    // identities instead of retaining another FEN in scarce S3 static DRAM.
    if (m_connectedPhase == 2U)
        return IsDuckGame() && m_duckTurnPhase == DuckTurnPhase::DuckRelocation &&
            m_pendingDuckTurn.valid && m_pendingDuckTurn.phonePlacement &&
            ConnectedHintFenMatches(m_pendingDuckTurn.afterFen);
    return IsDuckGame()
        ? m_duckHintTurnValid && m_duckHintFen.Equals(m_cachedFen.View()) && m_duckHintSquare == m_duckSquare
        : m_hintCachedMoveValid && m_hintCachedFen.Equals(m_cachedFen.View());
}

bool GamePersistenceCoordinator::ConnectedHintFenMatches(const FenString& fen) const {
    if (m_connectedRequestLength < 31U) return false;
    const size_t length = m_connectedRequestBytes[30];
    return length != 0U && 31U + length <= m_connectedRequestLength &&
        std::strlen(fen.CStr()) == length &&
        std::memcmp(fen.CStr(), m_connectedRequestBytes + 31U, length) == 0;
}

bool GamePersistenceCoordinator::IsConnectedDuckPlacementStable() const {
    const auto& model = m_stateMachine.GetChessInteractionModel();
    const auto& phase = model.phase;
    const UiOwner placing = m_engineDerived.sideToMove == SideToMove::White ? UiOwner::P1 : UiOwner::P2;
    return IsDuckGame() && m_duckTurnPhase == DuckTurnPhase::DuckRelocation &&
        m_pendingDuckTurn.valid && !m_pendingDuckTurn.capturedKing &&
        m_pendingDuckTurn.source == runtime::PhysicalTransitionSource::Human &&
        !m_initialDuckObstructionRelocationPending && !IsUndoActionPending() &&
        !m_externalizedDuckChessActionPending && !m_externalizedDuckRelocationActionPending &&
        !m_boardSettingsActive && !m_promotionPending && !m_stateMachine.HasCommittedMovePending() &&
        !m_stateMachine.IsTextOverlayActive() && !m_stateMachine.IsUndoPromptActive() &&
        !m_stateMachine.IsMoveSettlingActive() && !assistance_preferences::CpuOwns(m_settings, placing) &&
        phase.tag == runtime::ChessInteractionPhase::DuckRelocation &&
        phase.plan.kind == runtime::PhysicalTransitionKind::DuckRelocation &&
        phase.plan.source == runtime::PhysicalTransitionSource::Human &&
        phase.selectedSquare == runtime::CHESS_INTERACTION_INVALID_SQUARE &&
        phase.plan.moveFrom == m_duckSquare && phase.pendingActionToken == 0U &&
        phase.requiredAction == runtime::RequiredPhysicalAction::LiftPrimary &&
        phase.plan.progress.relocationsLiftedMask == 0U && phase.plan.progress.relocationsPlacedMask == 0U &&
        model.board.valid && model.board.occupiedMask == phase.plan.beforeOccupiedMask;
}

void GamePersistenceCoordinator::UpdateConnectedDuckPlacement() {
    m_connectedManualHintPending = false;
    if (m_connectedRequestActive) {
        if (m_connectedPhase != 2U) CancelConnectedHint();
        else (void)UpdateConnectedHint();
    }
    const bool sameOffer = m_connectedAttempted && m_connectedPhase == 2U &&
        m_connectedPositionRevision == m_stateMachine.GetChessInteractionModel().acknowledged.revision &&
        m_connectedDuckSquare == m_duckSquare && ConnectedHintFenMatches(m_pendingDuckTurn.afterFen);
    if (!sameOffer && !m_connectedRequestActive && m_connectedCancelId == 0U &&
        !m_pendingDuckTurn.phonePlacement && m_connectedPositionsSubscribed && ConnectedProviderReady()) {
        (void)BeginConnectedHint(m_coachingHintActive ? 3U : 1U, MakeHintThinkConfig(), 11U);
    }
    if (m_pendingDuckTurn.requiredDuckDestination >= 64U && !m_pendingDuckTurn.localPlacementTried &&
        !DeferLocalSearch()) {
        m_pendingDuckTurn.localPlacementTried = true;
        const uint8_t destination = FindDuckPlacementHint(m_pendingDuckTurn.afterFen.CStr());
        if (destination < 64U) {
            m_pendingDuckTurn.requiredDuckDestination = destination;
            m_stateMachine.SetDuckRelocationHint(m_duckSquare, destination);
        }
    }
    PublishVisiblePhoneHint();
}

bool GamePersistenceCoordinator::ConnectedHintContextValid() const {
    const bool placement = m_connectedPhase == 2U;
    if (!ConnectedProviderReady() || !m_connectedRequestActive ||
        m_cancelAllThinkingRequested || m_cancelCpuWorkRequested || m_cancelHintWorkRequested ||
        m_litchcraft.IsActive() || GuidedResumeActive() || m_boardSettingsActive ||
        IsGameOverVariantAware() || HasClockTerminalOutcome() || HasResignationOutcome() ||
        (placement ? !IsConnectedDuckPlacementStable() : !IsSearchStableIdle()) ||
        m_promotionPending || m_pendingCpuMoveUciValid ||
        m_pendingUndoCommand.kind != UndoCommandKind::None ||
        m_stateMachine.HasCommittedMovePending() ||
        (!placement && IsDuckGame() && (m_duckTurnPhase != DuckTurnPhase::ChessMove || m_pendingDuckTurn.valid)) ||
        !ConnectedHintFenMatches(placement ? m_pendingDuckTurn.afterFen : m_cachedFen) ||
        m_connectedPositionRevision != m_stateMachine.GetChessInteractionModel().acknowledged.revision ||
        (!placement && m_connectedPhase != (IsDuckGame() ? 1U : 0U)) ||
        m_connectedDuckSquare != (IsDuckGame() ? m_duckSquare : INVALID_DUCK_SQUARE) ||
        static_cast<uint32_t>(fxe::Millis() - m_connectedRequestAtMs) >= m_connectedBudgetMs)
        return false;
    if (!IsDuckGame() &&
        ClassicHasUnrepresentedRepetitionContext(m_undoHistoryFields, m_undoHistoryFieldCount))
        return false;
    // The immutable position revision above fences Duck history changes. Do
    // not rebuild its bounded history projection on repeated receipt polls.
    const UiOwner owner = m_engineDerived.sideToMove == SideToMove::White ? UiOwner::P1 : UiOwner::P2;
    const bool cpu = assistance_preferences::CpuOwns(m_settings, owner);
    if (m_connectedPurpose == 2U)
        return cpu && ReadVsCpuLevelSetting() == m_connectedSelectedLevel;
    return !cpu && (m_connectedRequestBytes[1] == connected_hint_wire::POSITION_KIND ||
                    (m_connectedPurpose == 3U ? m_coachingHintActive :
                    (m_connectedRequestBytes[0] == connected_hint_wire::PROGRESSIVE_VERSION ||
                     m_stateMachine.IsHintDisplayRequested())));
}

bool GamePersistenceCoordinator::BeginConnectedHint(const uint8_t purpose,
    const ThinkConfig& config, const uint8_t selectedLevel) {
    const bool placement = IsDuckGame() && m_duckTurnPhase == DuckTurnPhase::DuckRelocation;
    const uint8_t phase = placement ? 2U : (IsDuckGame() ? 1U : 0U);
    const auto& fen = placement ? m_pendingDuckTurn.afterFen : m_cachedFen;
    if (!ConnectedProviderReady() || m_connectedRequestActive || m_connectedCancelId != 0U ||
        m_connectedRequestId >= (UINT32_MAX >> 4U) ||
        (placement ? purpose == 2U || !m_connectedPositionsSubscribed || !IsConnectedDuckPlacementStable() : !IsHintSearchStableIdle()) ||
        m_litchcraft.IsActive() || GuidedResumeActive() || IsGameOverVariantAware() ||
        HasClockTerminalOutcome() || HasResignationOutcome() ||
        m_cancelAllThinkingRequested || m_cancelCpuWorkRequested || m_cancelHintWorkRequested ||
        (purpose != 2U && (placement ? m_pendingDuckTurn.phonePlacement : HasAcceptedConnectedHint()))) return false;
    if (!PhoneCanRepresentSearchContext(config, IsDuckGame(), m_undoHistoryFields,
                                        m_undoHistoryFieldCount)) {
        // Remember the local-only choice for this exact root so an automatic
        // arrival/subscription does not repeat the projection on every tick.
        const size_t fenLength = fen.View().size();
        if (fenLength != 0U && fenLength <= 127U) {
            m_connectedAttempted = true;
            m_connectedPurpose = purpose;
            m_connectedPhase = phase;
            m_connectedSelectedLevel = selectedLevel;
            m_connectedDuckSquare = IsDuckGame() ? m_duckSquare : INVALID_DUCK_SQUARE;
            m_connectedPositionRevision = m_stateMachine.GetChessInteractionModel().acknowledged.revision;
            m_connectedRequestLength = static_cast<uint8_t>(31U + fenLength);
            m_connectedRequestBytes[30] = static_cast<uint8_t>(fenLength);
            std::memcpy(m_connectedRequestBytes + 31U, fen.CStr(), fenLength);
            m_connectedOfferOnArrival = false;
        }
        return false;
    }
    const uint64_t revision = m_stateMachine.GetChessInteractionModel().acknowledged.revision;
    const bool sameRoot = m_connectedPhase == phase && m_connectedPositionRevision == revision &&
        m_connectedSelectedLevel == selectedLevel && (!IsDuckGame() || m_connectedDuckSquare == m_duckSquare) &&
        ConnectedHintFenMatches(fen);
    if (m_connectedAttempted && sameRoot && (m_connectedPurpose == purpose ||
        (m_connectedPositionsSubscribed && purpose != 2U && m_connectedPurpose != 2U))) return false;
    const bool progressive = m_connectedProviderVersion >= connected_hint_wire::PROGRESSIVE_VERSION;
    const uint16_t cap = purpose == 2U ? 250U : (progressive ? 5000U : 600U);
    // A finished board Hint can leave its own analysis budget exhausted.
    // The phone owns a fresh, bounded search of the validated position.
    const uint16_t searchBudget = purpose == 2U
        ? static_cast<uint16_t>(std::min<uint32_t>(cap, config.maxThinkMs)) : cap;
    const uint16_t floor = progressive && purpose != 2U
        ? static_cast<uint16_t>(std::min<uint32_t>(250U, config.minimumCalculationMs))
        : static_cast<uint16_t>(config.minimumCalculationMs);
    if (searchBudget == 0U || floor > searchBudget) return false;
    // This immutable authority is shared with physical destination guidance;
    // never consult the mutable engine while a worker owns it.
    if (!placement && (!m_cachedLegalDestMapValid || !m_cachedLegalDestFen.Equals(m_cachedFen.View()))) {
        if ((!IsDuckGame() && (m_hintThinking || m_vsCpuThinking || (UsesAsyncThinkWorker() && ThinkWorker().IsActive()))) ||
            !BuildCachedLegalDestinationsForCurrentPosition()) return false;
    }
    const size_t fenLength = fen.View().size();
    const uint8_t prefixCount = !IsDuckGame() && config.openingPrefix.fromCanonicalStart
        ? config.openingPrefix.moveCount : 0U;
    const size_t length = 31U + fenLength + 2U * prefixCount;
    if (fenLength == 0U || fenLength > 127U || prefixCount > THINK_OPENING_MAX_PLIES ||
        length > sizeof(m_connectedRequestBytes)) return false;
    for (uint8_t i = 0U; i < prefixCount; ++i) {
        const auto& move = config.openingPrefix.moves[i];
        if (move.fromSquare >= 64U || move.toSquare >= 64U || move.promotion != '\0') return false;
    }
    m_connectedAttempted = true;
    if (!sameRoot) m_connectedRefreshUsed = false;
    m_connectedOfferOnArrival = false;
    m_connectedUpdateCount = 0U;
    m_connectedPendingHintUse = false;
    m_connectedHintAccepted = false;
    ++m_connectedRequestId;
    m_connectedPurpose = purpose;
    m_connectedPhase = phase;
    m_connectedSelectedLevel = selectedLevel;
    m_connectedDuckSquare = IsDuckGame() ? m_duckSquare : INVALID_DUCK_SQUARE;
    m_connectedPositionRevision = m_stateMachine.GetChessInteractionModel().acknowledged.revision;
    m_connectedRequestAtMs = fxe::Millis();
    m_connectedReceiptFlags = 0U;
    m_connectedDepth = 0U;
    m_connectedFloorDepth = config.completedRootFloor.completedDepth;
    NoteConnectedEvent(SearchEvent::Requested);
    m_connectedBudgetMs = progressive && purpose != 2U ? searchBudget + FIRST_PHONE_RESULT_MS : FIRST_PHONE_RESULT_MS;
    auto* out = m_connectedRequestBytes;
    out[0] = m_connectedProviderVersion;
    out[1] = m_connectedPositionsSubscribed && purpose != 2U ? connected_hint_wire::POSITION_KIND : connected_hint_wire::REQUEST_KIND;
    Put32(out + 2U, m_connectedRequestId);
    out[6] = purpose; out[7] = m_connectedPhase;
    out[8] = selectedLevel; out[9] = config.difficulty;
    out[10] = (!IsDuckGame() && config.quickClassicProfile ? 1U : 0U) |
              (!IsDuckGame() && config.openingPrefix.fromCanonicalStart ? 2U : 0U);
    out[11] = m_connectedDuckSquare; Put16(out + 12U, searchBudget);
    Put16(out + 14U, floor);
    Put32(out + 16U, config.maxNodes);
    out[20] = static_cast<uint8_t>(std::min<uint32_t>(31U, config.maxDepth));
    Put16(out + 21U, config.firstRootNodeReserve);
    Put16(out + 23U, placement ? m_pendingDuckTurn.nextHalfmoveClockPlies : config.reversibleHalfmoves);
    Put32(out + 25U, config.rngSeed);
    out[29] = prefixCount; out[30] = static_cast<uint8_t>(fenLength);
    std::memcpy(out + 31U, fen.CStr(), fenLength);
    for (uint8_t i = 0; i < prefixCount; ++i) {
        out[31U + fenLength + i * 2U] = config.openingPrefix.moves[i].fromSquare;
        out[32U + fenLength + i * 2U] = config.openingPrefix.moves[i].toSquare;
    }
    m_connectedRequestLength = static_cast<uint8_t>(length);
    m_connectedRequestActive = true;
    m_connectedRequestSent = false;
    m_connectedResultPending = false;
    return true;
}

bool GamePersistenceCoordinator::PeekConnectedHintObject(uint8_t* bytes,
    const size_t capacity, size_t& length) const {
    length = 0U;
    if (m_connectedProviderVersion == 0U || bytes == nullptr) return false;
    if (m_connectedCancelId != 0U) {
        if (capacity < 6U) return false;
        bytes[0] = m_connectedCancelVersion; bytes[1] = 2U; Put32(bytes + 2U, m_connectedCancelId);
        length = 6U; return true;
    }
    if (!m_connectedRequestActive || m_connectedRequestSent ||
        capacity < m_connectedRequestLength) return false;
    std::memcpy(bytes, m_connectedRequestBytes, m_connectedRequestLength);
    length = m_connectedRequestLength;
    return true;
}

void GamePersistenceCoordinator::AcceptConnectedHintObject(uint32_t id, uint8_t kind) {
    if (kind == 2U && id == m_connectedCancelId) m_connectedCancelId = 0U;
    if (m_connectedRequestActive && kind == m_connectedRequestBytes[1] && id == m_connectedRequestId) {
        m_connectedRequestSent = true;
        m_connectedReceiptFlags |= 1U;
        NoteConnectedEvent(SearchEvent::Offered);
    }
}

bool GamePersistenceCoordinator::DeclineConnectedHint(const uint32_t id, const bool packetTooSmall) {
    if (!m_connectedRequestActive || id != m_connectedRequestId) return false;
    CancelConnectedHint(packetTooSmall ? SearchEvent::PacketTooSmall : SearchEvent::PeerDeclined);
    return true;
}

bool GamePersistenceCoordinator::ValidateConnectedHintMove(const uint8_t from,
    const uint8_t to, const uint8_t promotion, const uint8_t duckDestination) const {
    if (m_connectedPhase == 2U) {
        char piece = '\0';
        return from == INVALID_DUCK_SQUARE && to == INVALID_DUCK_SQUARE && promotion == 0U &&
            duckDestination < 64U && duckDestination != m_duckSquare && m_pendingDuckTurn.valid &&
            !TryGetFenPieceAtSquare(m_pendingDuckTurn.afterFen.CStr(), duckDestination, piece);
    }
    if (from >= 64U || to >= 64U || !CanonicalPromotion(promotion) ||
        !m_cachedLegalDestMapValid || !m_cachedLegalDestFen.Equals(m_cachedFen.View()) ||
        (m_cachedLegalComputedFromSquaresMask64 & (1ULL << from)) == 0ULL ||
        (m_cachedLegalDestByFromSquare[from] & (1ULL << to)) == 0ULL) return false;
    char piece = '\0';
    if (!TryGetFenPieceAtSquare(m_cachedFen.CStr(), from, piece)) return false;
    const bool promotes = (piece == 'P' && to < 8U) || (piece == 'p' && to >= 56U);
    if (promotes != (promotion != 0U)) return false;
    if (!IsDuckGame()) return duckDestination == INVALID_DUCK_SQUARE;
    UciMove uci;
    litch_max::DuckChessMoveResult applied;
    if (!litch_max::TryFormatUciMove(from, to, static_cast<char>(promotion), uci) ||
        !litch_max::TryApplyDuckMove(m_cachedFen.CStr(), m_duckSquare, uci.CStr(), applied)) return false;
    if (applied.capturedKing) return duckDestination == INVALID_DUCK_SQUARE;
    return duckDestination < 64U && duckDestination != m_duckSquare &&
           !TryGetFenPieceAtSquare(applied.resultingFen.CStr(), duckDestination, piece);
}

bool GamePersistenceCoordinator::SubmitConnectedHint(const uint32_t id,
    const uint8_t from, const uint8_t to, const uint8_t promotion, const uint8_t duckDestination,
    const connected_hint_wire::Action action, const uint8_t completedDepth, const bool fullRoot) {
    using connected_hint_wire::Action;
    const bool progressive = m_connectedRequestBytes[0] == connected_hint_wire::PROGRESSIVE_VERSION &&
                             m_connectedPurpose != 2U;
    if (id != m_connectedRequestId || !m_connectedRequestSent ||
        (m_connectedResultPending && (!progressive || m_connectedFinalResult))) return false;
    m_connectedReceiptFlags |= 2U;
    const bool cpuRoot = action == Action::CpuRoot && m_connectedPurpose == 2U &&
        m_connectedRequestBytes[0] == connected_hint_wire::PROGRESSIVE_VERSION &&
        completedDepth > 0U && completedDepth <= 15U &&
        (m_connectedRequestBytes[20] == 0U || completedDepth <= m_connectedRequestBytes[20]);
    if ((progressive ? (action != Action::HintUpdate && action != Action::HintFinal)
                     : action != Action::Result && !cpuRoot) ||
        (action == Action::HintUpdate && m_connectedUpdateCount >= 12U)) {
        NoteConnectedEvent(SearchEvent::InvalidAction);
        return false;
    }
    if (!ConnectedHintContextValid()) {
        CancelConnectedHint();
        return false;
    }
    if (!ValidateConnectedHintMove(from, to, promotion, duckDestination)) {
        CancelConnectedHint(SearchEvent::InvalidMove);
        return false;
    }
    NoteConnectedEvent(SearchEvent::Received);
    m_connectedFrom = from; m_connectedTo = to; m_connectedPromotion = promotion;
    m_connectedDuckDestination = duckDestination;
    m_connectedDepth = cpuRoot ? completedDepth : 0U;
    if (cpuRoot && fullRoot) m_connectedReceiptFlags |= 8U;
    m_connectedResultPending = true;
    m_connectedFinalResult = action != Action::HintUpdate;
    return true;
}

bool GamePersistenceCoordinator::UpdateConnectedHint() {
    if (!m_connectedRequestActive) return false;
    if (!ConnectedHintContextValid()) { CancelConnectedHint(); return false; }
    if (!m_connectedResultPending) return false;
    // Until physical guidance owns the accepted move, the current link and
    // board position must still authorize the phone result.
    if (!ValidateConnectedHintMove(m_connectedFrom, m_connectedTo, m_connectedPromotion,
                                    m_connectedDuckDestination)) { CancelConnectedHint(SearchEvent::InvalidMove); return false; }
    const uint8_t from = m_connectedFrom, to = m_connectedTo, promotion = m_connectedPromotion;
    UciMove uci;
    if (m_connectedPhase != 2U && !litch_max::TryFormatUciMove(from, to, static_cast<char>(promotion), uci)) {
        CancelConnectedHint(SearchEvent::InvalidMove);
        return false;
    }
    if (m_connectedPurpose == 2U) {
        bool capture = false;
        bool hasDuckDestination = false;
        uint8_t captureSquare = to;
        if (IsDuckGame()) {
            litch_max::DuckChessMoveResult applied;
            (void)litch_max::TryApplyDuckMove(m_cachedFen.CStr(), m_duckSquare, uci.CStr(), applied);
            capture = applied.captureSquareValid; captureSquare = applied.captureSquare;
            hasDuckDestination = !applied.capturedKing;
        } else {
            (void)game_persistence_update_internal::TryComputeCpuCaptureSquareAndIsCapture(
                m_cachedFen.CStr(), from, to, captureSquare, capture);
        }
        if (!ConnectedHintContextValid()) { CancelConnectedHint(); return false; }
        m_pendingCpuDuckDestinationValid = hasDuckDestination;
        m_pendingCpuDuckDestination = m_connectedDuckDestination;
        m_pendingCpuMoveUciValid = true; m_pendingCpuMoveUci = uci;
        m_pendingCpuMoveFrom = from; m_pendingCpuMoveTo = to;
        m_pendingCpuMoveCaptureSquareValid = capture;
        m_pendingCpuMoveCaptureSquare = capture ? captureSquare : 0U;
        if (IsDuckGame()) QueuePendingDuckCpuMoveIfStable(true);
        else (void)QueueLiveCpuMove(from, to, capture, captureSquare, static_cast<char>(promotion));
        if (!m_stateMachine.HasQueuedCpuMove()) {
            m_pendingCpuMoveUciValid = false;
            m_pendingCpuDuckDestinationValid = false;
            CancelConnectedHint(SearchEvent::QueueRejected);
            return false;
        }
    } else {
        const bool placement = m_connectedPhase == 2U;
        const bool changed = !HasAcceptedConnectedHint() || (placement
            ? m_pendingDuckTurn.requiredDuckDestination != m_connectedDuckDestination
            : !m_connectedAcceptedUci.Equals(uci.View()) ||
                (IsDuckGame() && m_duckHintTurn.duckDestination != m_connectedDuckDestination));
        if (!changed) {
            NoteConnectedEvent(SearchEvent::Accepted);
            m_connectedResultPending = false;
            if (m_connectedFinalResult) {
                m_connectedRequestActive = false;
                m_connectedRequestSent = false;
            }
            return false;
        }
        if (placement) {
            m_pendingDuckTurn.requiredDuckDestination = m_connectedDuckDestination;
            m_pendingDuckTurn.phonePlacement = true;
            m_stateMachine.SetDuckRelocationHint(m_duckSquare, m_connectedDuckDestination);
        } else if (IsDuckGame()) {
            ThinkCandidate candidate;
            candidate.fromSquare = m_connectedFrom; candidate.toSquare = m_connectedTo;
            candidate.promotion = static_cast<char>(m_connectedPromotion);
            candidate.isDuck = true; candidate.duckDestination = m_connectedDuckDestination;
            candidate.capturedKing = m_connectedDuckDestination == INVALID_DUCK_SQUARE;
            if (!CacheLiveDuckHint(candidate)) { CancelConnectedHint(); return false; }
        } else {
            CacheHintMoveForCurrentPosition(m_connectedFrom, m_connectedTo);
            if (CanPublishHint(m_connectedFrom, m_connectedTo))
                m_stateMachine.SetHintMoveSquares(m_connectedFrom, m_connectedTo);
        }
        m_connectedHintAccepted = true;
        m_connectedAcceptedUci = uci;
        if (m_hintThinking && !(m_coachingHintActive && !IsDuckGame())) {
            m_connectedHintCleanupPending = true;
        }
        m_connectedPendingHintUse = true;
    }
    if (m_connectedUpdateCount == 0U) ++m_connectedAcceptedCount;
    ++m_connectedUpdateCount;
    m_connectedReceiptFlags |= 4U;
    NoteConnectedEvent(SearchEvent::Accepted);
    CapturePhoneDecision();
    if (m_connectedPurpose == 2U) {
        m_phoneAcceptance = m_phoneDecision;
        m_phoneAcceptanceRevision = m_phoneDecisionRevision;
    } else {
        PublishVisiblePhoneHint();
    }
    if (m_connectedFinalResult) {
        m_connectedRequestActive = false;
        m_connectedRequestSent = false;
    }
    m_connectedResultPending = false;
    if (m_connectedHintCleanupPending && !DrainConnectedCpuCleanup()) return true;
    if (m_connectedPurpose == 2U) {
        // The ordinary physical prompt now owns this accepted decision. A
        // disconnect during cancellation cannot revoke it or restart search.
        m_connectedCpuCleanupPending = true;
        (void)DrainConnectedCpuCleanup();
        return true;
    }
    return false;
}

bool GamePersistenceCoordinator::DrainConnectedCpuCleanup() {
    if (m_connectedHintCleanupPending) {
        if (m_hintThinking && !(m_coachingHintActive && !IsDuckGame())) {
            // Stop only the discarded local Hint calculation. Its accepted tuple,
            // presentation and the human position remain valid.
            if (UsesAsyncThinkWorker()) {
                if (!ThinkWorker().CancelAndJoin(m_engine)) return false;
            } else m_engine.CancelThink();
            RetireThinkDiagnostics(ThinkRequestKind::Hint);
            m_hintThinking = false;
            m_hintPendingStart = false;
            m_stateMachine.SetHintThinkingActive(false);
            m_stateMachine.SetHintFeedbackPending(false);
        }
        m_connectedHintCleanupPending = false;
    }
    if (!m_connectedCpuCleanupPending) return true;
    if (!QuiesceAllThinking()) return false;
    m_connectedCpuCleanupPending = false;
    if (m_pendingCpuMoveUciValid && m_stateMachine.HasQueuedCpuMove())
        (void)PersistSnapshotDeferredWithRetries("connected_cpu_move_selected", false);
    return true;
}

void GamePersistenceCoordinator::OfferConnectedSearchIfReady(bool cpuTurn, uint32_t level) {
    if (!ConnectedProviderReady() || m_connectedRequestActive || !IsHintSearchStableIdle()) return;
    if (cpuTurn) {
        if (!m_vsCpuThinking || !m_connectedOfferOnArrival || m_connectedCancelId != 0U) return;
        m_connectedOfferOnArrival = false;
        ThinkConfig config = MakeCpuThinkConfig(level);
        (void)BeginConnectedHint(2U, config, static_cast<uint8_t>(level));
    } else if (!m_vsCpuThinking && !HasAcceptedConnectedHint() &&
              (m_connectedProviderVersion >= connected_hint_wire::PROGRESSIVE_VERSION ||
               m_coachingHintActive || m_stateMachine.IsHintDisplayRequested())) {
        const uint8_t purpose = m_coachingHintActive ? 3U : 1U;
        if (m_connectedAttempted && m_connectedPhase == (IsDuckGame() ? 1U : 0U) &&
            (m_connectedPurpose == purpose || (m_connectedPositionsSubscribed && m_connectedPurpose != 2U)) &&
            m_connectedPositionRevision == m_stateMachine.GetChessInteractionModel().acknowledged.revision &&
            (!IsDuckGame() || m_connectedDuckSquare == m_duckSquare) && ConnectedHintFenMatches(m_cachedFen)) return;
        (void)BeginConnectedHint(purpose, MakeHintThinkConfig(), 11U);
    }
}

void GamePersistenceCoordinator::CapturePhoneDecision() {
    auto& body = m_phoneDecision;
    body[0] = 0x10U | m_connectedPurpose | (IsDuckGame() ? 4U : 0U) |
        (m_engineDerived.sideToMove == SideToMove::Black ? 8U : 0U);
    Put16(body.data() + 1U, static_cast<uint16_t>(
        std::min<uint32_t>(65535U, fxe::Millis() - m_connectedRequestAtMs)));
    const bool placement = m_connectedPhase == 2U;
    const char* const homeFen = placement ? GetHomePresentationFen() : nullptr;
    const uint32_t fenCrc = placement ? fxe::Crc32(reinterpret_cast<const uint8_t*>(homeFen), std::strlen(homeFen))
        : fxe::Crc32(m_connectedRequestBytes + 31U, m_connectedRequestBytes[30]);
    Put32(body.data() + 3U, fxe::Crc32(&m_connectedDuckSquare, 1U, ~fenCrc));
    const uint8_t from = placement ? m_pendingDuckTurn.undoFields[5] : m_connectedFrom;
    const uint8_t to = placement ? m_pendingDuckTurn.undoFields[6] : m_connectedTo;
    const auto suffix = placement ? m_pendingDuckTurn.undoFields[4] : m_connectedPromotion;
    const uint32_t promotion = suffix == 'q' ? 1U : suffix == 'r' ? 2U :
        suffix == 'b' ? 3U : suffix == 'n' ? 4U : 0U;
    const uint32_t duck = m_connectedDuckDestination < 64U ? m_connectedDuckDestination : 64U;
    const uint32_t tuple = from | uint32_t(to) << 6U | promotion << 12U | duck << 15U |
                           (placement ? (1UL << 22U) : 0U);
    for (uint8_t i = 0U; i < 3U; ++i) body[7U+i] = static_cast<uint8_t>(tuple >> (8U*i));
    m_phoneDecisionRevision = (m_connectedRequestId << 4U) | uint32_t(m_connectedUpdateCount - 1U);
}

void GamePersistenceCoordinator::PublishVisiblePhoneHint() {
    if (!m_connectedPendingHintUse || !HasAcceptedConnectedHint() || !m_stateMachine.IsHintDisplayRequested()) return;
    const auto shown = m_stateMachine.GetVisibleHintPresentation();
    const uint32_t tuple = uint32_t(m_phoneDecision[7]) | (uint32_t(m_phoneDecision[8]) << 8U) |
                           (uint32_t(m_phoneDecision[9]) << 16U);
    const uint32_t duck = (tuple >> 15U) & 127U;
    const bool placement = (tuple & (1UL << 22U)) != 0U;
    if (placement) {
        if (!IsConnectedDuckPlacementStable() || shown.fromSquare != m_duckSquare || shown.toSquare != duck) return;
    } else if (shown.fromSquare != (tuple & 63U) || shown.toSquare != ((tuple >> 6U) & 63U)) {
        return;
    }
    if (!placement && duck < 64U) {
        // The physical compositor normally keeps the selected continuation
        // attached to the visible chess step. A primary-only projection still
        // identifies that move if its current compound presentation agrees.
        const auto visible = shown.duckFromSquare < 64U || shown.duckToSquare < 64U
            ? shown : runtime::VisibleHintPresentation(m_stateMachine.GetRenderState());
        if (visible.fromSquare != shown.fromSquare || visible.toSquare != shown.toSquare ||
            visible.duckFromSquare != m_connectedDuckSquare || visible.duckToSquare != duck) return;
    }
    m_phoneAcceptance = m_phoneDecision;
    m_phoneAcceptanceRevision = m_phoneDecisionRevision;
    m_connectedPendingHintUse = false;
}

void GamePersistenceCoordinator::ClearPhoneUse() {
    CancelConnectedHint();
    m_connectedAttempted = false;
    m_connectedPendingHintUse = false;
    ClearPhoneReceipt();
}

void GamePersistenceCoordinator::RetirePriorCpuReceipt() {
    if ((m_phoneAcceptance[0] & 3U) == 2U) ClearPhoneReceipt();
}

void GamePersistenceCoordinator::ClearPhoneReceipt() {
    if (m_phoneAcceptanceRevision == 0U) return;
    m_phoneAcceptance.fill(0U);
    m_phoneAcceptance[0] = 0x10U;
    // Retire the displayed request, including when a newer hidden offer exists.
    m_phoneAcceptanceRevision |= 15U;
}
} // namespace modules
