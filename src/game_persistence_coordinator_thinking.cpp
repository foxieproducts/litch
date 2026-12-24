#include "modules/game_persistence_coordinator.hpp"

#include "modules/beginner_mode_policy.hpp"
#include "modules/initial_fen.hpp"
#include "modules/vs_cpu_difficulty.hpp"
#include <litch_max/chess_notation.hpp>
#include <litch_max/chess_strings.hpp>
#include <litch_max/classic_repetition_history.hpp>
#include <litch_max/duck_chess_rules.hpp>
#include <cstring>

namespace modules {
namespace {

constexpr uint32_t CPU_FAILURE_RETRY_MS = 1000U;

struct FenField {
    const char* data = nullptr;
    uint8_t size = 0U;
};

bool ReadFenFields(const char* fen, FenField (&fields)[4]) {
    if (fen == nullptr)
        return false;
    const char* p = fen;
    for (uint8_t i = 0U; i < 4U; ++i) {
        while (*p == ' ')
            ++p;
        if (*p == '\0')
            return false;
        fields[i].data = p;
        while (*p != '\0' && *p != ' ')
            ++p;
        const std::size_t length = static_cast<std::size_t>(p - fields[i].data);
        if (length == 0U || length > UINT8_MAX)
            return false;
        fields[i].size = static_cast<uint8_t>(length);
    }
    return true;
}

bool SameFenField(const FenField& left, const FenField& right) {
    return left.size == right.size && std::memcmp(left.data, right.data, left.size) == 0;
}

bool IsSidePiece(const char piece, const uint8_t side) {
    return side == 0U ? (piece >= 'A' && piece <= 'Z')
                      : (piece >= 'a' && piece <= 'z');
}

bool IsQuietHistoryPiece(const char piece, const uint8_t side) {
    if (!IsSidePiece(piece, side))
        return false;
    const char type = piece >= 'a' ? static_cast<char>(piece - ('a' - 'A')) : piece;
    return type == 'N' || type == 'B' || type == 'R' || type == 'Q' || type == 'K';
}

struct MateProgress {
    uint8_t edge = 0U;
    uint8_t corner = 0U;
    uint8_t kingDistance = 0U;
    uint8_t majorDistance = 8U;
};

bool GetMateProgress(const std::array<char, 64>& pieces, const uint8_t attacker, MateProgress& out) {
    uint8_t loneKing = 64U, ownKing = 64U;
    uint8_t lonePieces = 0U, ownMaterial = 0U;
    for (uint8_t sq = 0U; sq < 64U; ++sq) {
        const char piece = pieces[sq];
        if (piece == '\0')
            continue;
        if (IsSidePiece(piece, attacker)) {
            const char type = piece >= 'a' ? static_cast<char>(piece - ('a' - 'A')) : piece;
            if (type == 'K')
                ownKing = sq;
            else if (type == 'Q' || type == 'R' || type == 'B') {
                ++ownMaterial;
            } else
                return false;
        } else {
            if (piece != (attacker == 0U ? 'k' : 'K'))
                return false;
            loneKing = sq;
            ++lonePieces;
        }
    }
    if (loneKing >= 64U || ownKing >= 64U || lonePieces != 1U || ownMaterial == 0U)
        return false;
    const uint8_t file = loneKing % 8U, rank = loneKing / 8U;
    const uint8_t df = file < 4U ? file : static_cast<uint8_t>(7U - file);
    const uint8_t dr = rank < 4U ? rank : static_cast<uint8_t>(7U - rank);
    out.edge = df < dr ? df : dr;
    out.corner = df > dr ? df : dr;
    const uint8_t kx = ownKing % 8U > file ? ownKing % 8U - file : file - ownKing % 8U;
    const uint8_t ky = ownKing / 8U > rank ? ownKing / 8U - rank : rank - ownKing / 8U;
    out.kingDistance = kx > ky ? kx : ky;
    for (uint8_t sq = 0U; sq < 64U; ++sq) {
        const char piece = pieces[sq];
        if (!IsSidePiece(piece, attacker))
            continue;
        const char type = piece >= 'a' ? static_cast<char>(piece - ('a' - 'A')) : piece;
        if (type != 'Q' && type != 'R' && type != 'B')
            continue;
        const uint8_t x = sq % 8U > file ? sq % 8U - file : file - sq % 8U;
        const uint8_t y = sq / 8U > rank ? sq / 8U - rank : rank - sq / 8U;
        const uint8_t d = x > y ? x : y;
        if (d < out.majorDistance)
            out.majorDistance = d;
    }
    return true;
}

void FindProgressDuckMove(const game_history::Position& current,
                          const DuckHistoryView& history,
                          ThinkConfig& config) {
    if (history.count < 8U)
        return;
    std::array<char, 64> currentPieces{};
    uint8_t ignoredDuck = game_history::INVALID_SQUARE;
    current.CopyPlacement(currentPieces, ignoredDuck);
    uint8_t attacker = 2U;
    for (uint8_t side = 0U; side < 2U; ++side) {
        MateProgress ignored{};
        if (GetMateProgress(currentPieces, side, ignored)) {
            if (attacker != 2U)
                return;
            attacker = side;
        }
    }
    if (attacker > 1U)
        return;
    FenString currentFen;
    FenField currentFields[4]{};
    if (!game_history::DecodePosition(current, game_history::Variant::Classic,
                                      currentFen, ignoredDuck) ||
        !ReadFenFields(currentFen.CStr(), currentFields) ||
        currentFields[1].size != 1U ||
        currentFields[1].data[0] != (attacker == 0U ? 'w' : 'b'))
        return;
    MateProgress currentProgress{};
    if (!GetMateProgress(currentPieces, attacker, currentProgress))
        return;
    const auto at = [&](uint16_t ordinal) -> const game_history::Position& {
        return history.positions[(history.start + ordinal) % history.capacity];
    };
    const uint8_t windows[2] = {8U, 12U};
    for (uint8_t wi = 0U; wi < 2U; ++wi) {
        const uint8_t plies = windows[wi];
        if (history.count < plies)
            continue;
        const uint16_t start = static_cast<uint16_t>(history.count - plies);
        FenString oldFen;
        uint8_t oldDuck = game_history::INVALID_SQUARE;
        FenField oldFields[4]{};
        std::array<char, 64> rootPieces{};
        at(start).CopyPlacement(rootPieces, oldDuck);
        if (!game_history::DecodePosition(at(start), game_history::Variant::Classic,
                                          oldFen, oldDuck) ||
            !ReadFenFields(oldFen.CStr(), oldFields) ||
            !SameFenField(currentFields[1], oldFields[1]) ||
            !SameFenField(currentFields[2], oldFields[2]) ||
            !SameFenField(currentFields[3], oldFields[3]))
            continue;
        bool sameOwnFormation = true;
        for (uint8_t sq = 0U; sq < 64U; ++sq) {
            if (IsSidePiece(currentPieces[sq], attacker) != IsSidePiece(rootPieces[sq], attacker) ||
                (IsSidePiece(currentPieces[sq], attacker) && currentPieces[sq] != rootPieces[sq])) {
                sameOwnFormation = false;
                break;
            }
        }
        if (!sameOwnFormation)
            continue;
        MateProgress oldProgress{};
        if (!GetMateProgress(rootPieces, attacker, oldProgress) ||
            currentProgress.edge < oldProgress.edge ||
            currentProgress.corner < oldProgress.corner ||
            currentProgress.kingDistance < oldProgress.kingDistance ||
            currentProgress.majorDistance < oldProgress.majorDistance)
            continue;
        uint8_t moveFrom[6]{}, moveTo[6]{};
        std::array<char, 64> after{};
        uint8_t attackerMoves = 0U, previousSide = 2U;
        bool valid = true;
        for (uint16_t ply = start; ply < history.count; ++ply) {
            const uint16_t field = ply * UNDO_HISTORY_FIELDS_PER_MOVE;
            const uint8_t side = history.undoFields[field];
            const char piece = static_cast<char>(history.undoFields[field + 1U]);
            const uint8_t from = history.undoFields[field + 5U];
            const uint8_t to = history.undoFields[field + 6U];
            const uint8_t duckFrom = history.duckFrom[ply], duckTo = history.duckTo[ply];
            if (side > 1U || (previousSide != 2U && side == previousSide) ||
                !IsQuietHistoryPiece(piece, side) || from >= 64U || to >= 64U || from == to ||
                history.undoFields[field + 2U] != 0U || history.undoFields[field + 3U] != 255U ||
                history.undoFields[field + 4U] != 0U || duckFrom >= 64U ||
                duckTo >= 64U || duckFrom == duckTo ||
                duckTo != (ply + 1U < history.count ? history.duckFrom[ply + 1U]
                                                    : history.duckSquare) ||
                ((piece == 'K' || piece == 'k') && from / 8U == to / 8U &&
                 (from % 8U + 2U == to % 8U || to % 8U + 2U == from % 8U))) {
                valid = false;
                break;
            }
            oldDuck = game_history::INVALID_SQUARE;
            if (!game_history::DecodePosition(at(ply), game_history::Variant::Classic,
                                              oldFen, oldDuck) ||
                !ReadFenFields(oldFen.CStr(), oldFields) ||
                oldFields[1].size != 1U ||
                oldFields[1].data[0] != (side == 0U ? 'w' : 'b') ||
                !SameFenField(currentFields[2], oldFields[2]) ||
                !SameFenField(currentFields[3], oldFields[3])) {
                valid = false;
                break;
            }
            previousSide = side;
            if (side == attacker) {
                if (attackerMoves >= 6U) {
                    valid = false;
                    break;
                }
                moveFrom[attackerMoves] = from;
                moveTo[attackerMoves++] = to;
            }
            at(ply).CopyPlacement(rootPieces, ignoredDuck);
            at(static_cast<uint16_t>(ply + 1U)).CopyPlacement(after, ignoredDuck);
            if (rootPieces[from] != piece || rootPieces[to] != '\0' ||
                after[from] != '\0' || after[to] != piece) {
                valid = false;
                break;
            }
            for (uint8_t sq = 0U; sq < 64U; ++sq) {
                if (sq != from && sq != to && rootPieces[sq] != after[sq]) {
                    valid = false;
                    break;
                }
            }
            if (!valid)
                break;
        }
        if (!valid || (attackerMoves != 4U && attackerMoves != 6U) ||
            history.undoFields[static_cast<uint16_t>(start * UNDO_HISTORY_FIELDS_PER_MOVE)] != attacker)
            continue;
        const uint8_t period = static_cast<uint8_t>(attackerMoves / 2U);
        if ((period != 2U && period != 3U) || moveTo[period * 2U - 1U] != moveFrom[0])
            continue;
        for (uint8_t i = 0U; i < period; ++i) {
            if (moveFrom[i] != moveFrom[i + period] || moveTo[i] != moveTo[i + period] ||
                (i > 0U && moveTo[i - 1U] != moveFrom[i])) {
                valid = false;
                break;
            }
        }
        if (!valid)
            continue;
        litch_max::UciMove move;
        litch_max::DuckChessMoveResult applied;
        if (!litch_max::TryFormatUciMove(moveFrom[0], moveTo[0], '\0', move) ||
            !litch_max::TryApplyDuckMove(currentFen.CStr(), history.duckSquare,
                                         move.CStr(), applied) ||
            applied.capturedPieceValid)
            continue;
        config.duckRepeatedFrom = moveFrom[0];
        config.duckRepeatedTo = moveTo[0];
        return;
    }
}

} // namespace

ThinkConfig GamePersistenceCoordinator::MakeCpuThinkConfig(
    const uint32_t vsCpuLevel) const {
    // Only a retained line from the actual opening proves an early turn.
    // Imported positions and truncated/unknown prefixes use full strength.
    // Committed history survives reload and excludes queued physical moves;
    // Undo naturally restores the corresponding point in the ramp.
    const bool completeOpeningHistory = m_gameHistoryPersistence.valid &&
        m_gameHistoryPersistence.present && !m_gameHistoryPersistence.captureIncomplete &&
        m_undoBaseFen.Equals(INITIAL_FEN);
    const uint32_t completedTurns = completeOpeningHistory
        ? GetUndoHistoryMoveCount() / 2U : 2U;
    ThinkConfig config = MakeThinkConfigForVsCpuTurn(vsCpuLevel, completedTurns, m_vsCpuRngSeed,
        IsDuckGame() ? CpuSearchVariant::Duck : CpuSearchVariant::Classic);
    (void)ApplyBoardClassicLevel11Cap(config, vsCpuLevel, !IsDuckGame());
    FillChessKnowledgeContext(config);
    return config;
}

bool GamePersistenceCoordinator::IsCpuRetryReady() const {
    return !m_cpuRetryElapsed.Started() ||
           m_cpuRetryElapsed.HasElapsed(CPU_FAILURE_RETRY_MS);
}

bool GamePersistenceCoordinator::UsesAsyncThinkWorker() const {
#ifdef ARDUINO
    return true;
#else
    return m_asyncThinkWorkerOverride != nullptr || m_benchmarkActive || m_ponderThinking;
#endif
}

AsyncThinkWorker& GamePersistenceCoordinator::ThinkWorker() {
    return m_asyncThinkWorkerOverride != nullptr
               ? *m_asyncThinkWorkerOverride
               : m_asyncThinkWorker;
}

const AsyncThinkWorker& GamePersistenceCoordinator::ThinkWorker() const {
    return m_asyncThinkWorkerOverride != nullptr
               ? *m_asyncThinkWorkerOverride
               : m_asyncThinkWorker;
}

bool GamePersistenceCoordinator::QuiesceAllThinking() {
    // Preserve qualified speculative work for an exact physical human commit.
    CancelPonder(false);
    if (m_ponderThinking) {
        if (ThinkWorker().IsActive()) return false;
        // Reap only after the final publication and worker statistics are copied.
        CollectPonderResult();
    }
    m_cpuRetryElapsed = fxc::ElapsedTime{};
    m_cpuThinkingEstimate.Clear();
    m_stateMachine.SetCpuThinkingActive(false);
    if (m_vsCpuThinking) RetireThinkDiagnostics(ThinkRequestKind::Cpu);
    if (m_hintThinking) RetireThinkDiagnostics(ThinkRequestKind::Hint);
    if (m_benchmarkActive) StopBenchmark();
    const bool coordinatorOwnsSearch = m_vsCpuThinking || m_hintThinking || m_benchmarkActive || m_ponderThinking;
    const bool workerActive = UsesAsyncThinkWorker() &&
                              ThinkWorker().IsActive();
    if (coordinatorOwnsSearch || workerActive) {
        if (UsesAsyncThinkWorker()) {
            if (!ThinkWorker().CancelAndJoin(m_engine)) {
                return false;
            }
        } else {
            // Default native tests poll the engine synchronously and have no
            // worker thread to reap.
            m_engine.CancelThink();
        }
    } else if (UsesAsyncThinkWorker()) {
        // Reap/discard a result which completed just before this call. This is
        // nonblocking because IsActive() is already false.
        if (!ThinkWorker().CancelAndJoin(m_engine)) {
            return false;
        }
    }

    RefreshThinkDiagnostics();
    m_benchmarkActive = false;
    m_ponderThinking = false;
    m_vsCpuThinking = false;
    m_hintThinking = false;
    m_stateMachine.SetHintThinkingActive(false);
    return true;
}

void GamePersistenceCoordinator::RequestCancelCpuWork() {
    CancelConnectedHint();
    CancelPonder(true);
    StopBenchmark();
    RetireThinkDiagnostics(ThinkRequestKind::Cpu);
    m_cpuRetryElapsed = fxc::ElapsedTime{};
    m_cpuThinkingEstimate.Clear();
    m_stateMachine.SetCpuThinkingActive(false);
    ClearPendingCpuMoveSelection();
    m_stateMachine.CancelQueuedCpuMove();
    m_cancelCpuWorkRequested = true;
    if (m_vsCpuThinking) {
        m_engine.CancelThink();
    }
}

void GamePersistenceCoordinator::RequestCancelHintWorkAndRestart() {
    CancelPonder(true);
    StopBenchmark();
    RetireThinkDiagnostics(ThinkRequestKind::Hint);
    m_stateMachine.SetHintThinkingActive(false);
    m_stateMachine.SetHintDisplayRequested(false);
    m_stateMachine.ClearHintMove();
    m_hintPendingStart = false;
    m_hintLastSideToMoveValid = false;
    ResetHintRetry();
    ClearCachedHintResults();
    m_cancelHintWorkRequested = true;
    if (m_hintThinking) {
        m_engine.CancelThink();
    }
}

bool GamePersistenceCoordinator::IsSearchStableIdle() const {
    const runtime::TaggedInteractionState& phase =
        m_stateMachine.GetChessInteractionModel().phase;
    return phase.tag == runtime::ChessInteractionPhase::Idle &&
           !m_stateMachine.IsMoveSettlingActive() &&
           !m_stateMachine.HasQueuedCpuMove() &&
           !m_stateMachine.IsPlacementModeActive() &&
           !m_stateMachine.IsTextOverlayActive() &&
           !m_stateMachine.IsKingQueenSwapPromptActive() &&
           !m_stateMachine.IsUndoPromptActive() &&
           !m_stateMachine.IsPromotionActive() &&
           m_stateMachine.IsExpectedOccupancyMatched() &&
           !m_stateMachine.HasHumanIllegal() &&
           !m_stateMachine.HasCpuIllegal();
}

bool GamePersistenceCoordinator::IsHintSearchStableIdle() const {
    return !m_boardSettingsActive && IsSearchStableIdle();
}

bool GamePersistenceCoordinator::CanPublishHint(
    const uint8_t fromSquare, const uint8_t toSquare) const {
    if (m_boardSettingsActive) {
        return false;
    }
    if (IsHintSearchStableIdle()) {
        return true;
    }
    if (!IsMatchingHumanHintPickup(
            m_stateMachine.GetChessInteractionModel().phase, fromSquare) ||
        toSquare >= 64U ||
        ((m_stateMachine.GetValidDestMask() >> toSquare) & 1ULL) == 0ULL ||
        m_stateMachine.IsPlacementModeActive() ||
        m_stateMachine.IsTextOverlayActive() ||
        m_stateMachine.IsKingQueenSwapPromptActive() ||
        m_stateMachine.IsUndoPromptActive() ||
        m_stateMachine.IsPromotionActive() ||
        m_stateMachine.IsMoveSettlingActive() ||
        m_stateMachine.HasQueuedCpuMove() ||
        m_stateMachine.HasHumanIllegal() || m_stateMachine.HasCpuIllegal()) {
        return false;
    }
    uint8_t renderedFrom = 64U;
    uint8_t renderedTo = 64U;
    // First publication may arrive during pickup. A visible suggestion is
    // immutable until Idle, even if a later result has naturally completed.
    return !m_stateMachine.IsHintDisplayRequested() ||
           !m_stateMachine.TryGetHintMoveSquares(renderedFrom, renderedTo) ||
           (renderedFrom == fromSquare && renderedTo == toSquare);
}

void FindRepeatedDuckMove(const game_history::Position& current,
                          const DuckHistoryView& history, ThinkConfig& config) {
    config.duckRepeatedFrom = config.duckRepeatedTo = 64U;
    if (!history.positions || !history.undoFields || !history.duckFrom || !history.duckTo ||
        !history.capacity || history.start >= history.capacity || history.size != history.count + 1U ||
        history.size > history.capacity || history.duckSquare >= 64U) return;
    const auto at = [&](uint16_t ordinal) -> const game_history::Position& {
        return history.positions[(history.start + ordinal) % history.capacity];
    };
    if (!game_history::SamePositionAuthority(current, at(history.count))) return;
    // Find a matching packed position first. Ordinary positions need no
    // FEN reconstruction or move application during preflight.
    uint16_t match = history.count;
    for (uint16_t n = history.count; n > 0U && history.count - n < 16U; --n) {
        if (game_history::SamePositionAuthority(current, at(n - 1U))) { match = n - 1U; break; }
    }
    if (match == history.count) {
        FindProgressDuckMove(current, history, config);
        return;
    }
    uint8_t duck = history.duckSquare;
    uint8_t previousSide = 2U;
    // Validate the aligned quiet suffix. Only the matched transition
    // needs a full rules check.
    for (uint16_t n = history.count; n > match; --n) {
        const uint16_t ply = n - 1U;
        const uint16_t field = ply * UNDO_HISTORY_FIELDS_PER_MOVE;
        const uint8_t side = history.undoFields[field];
        const char piece = static_cast<char>(history.undoFields[field + 1U]);
        const uint8_t from = history.undoFields[field + 5U];
        const uint8_t to = history.undoFields[field + 6U];
        const uint8_t duckFrom = history.duckFrom[ply], duckTo = history.duckTo[ply];
        const bool quietPiece = side == 0U
            ? (piece == 'N' || piece == 'B' || piece == 'R' || piece == 'Q' || piece == 'K')
            : (piece == 'n' || piece == 'b' || piece == 'r' || piece == 'q' || piece == 'k');
        if (side > 1U || from >= 64U || to >= 64U || from == to ||
            history.undoFields[field + 2U] != 0U || history.undoFields[field + 3U] != 255U ||
            history.undoFields[field + 4U] != 0U || !quietPiece ||
            duckFrom >= 64U || duckTo != duck || duckFrom == duckTo) return;
        if ((piece == 'K' || piece == 'k') && from / 8U == to / 8U &&
            (from % 8U + 2U == to % 8U || to % 8U + 2U == from % 8U)) return;
        const auto& before = at(ply);
        if (previousSide != 2U && side == previousSide) return;
        previousSide = side;
        // The matching suffix is uncommon. Check its recorded move endpoints
        // against the journal's decoded placement before trusting the hint.
        std::array<char, 64> beforePieces{}, afterPieces{};
        uint8_t ignored = game_history::INVALID_SQUARE;
        before.CopyPlacement(beforePieces, ignored);
        at(n).CopyPlacement(afterPieces, ignored);
        if (beforePieces[from] != piece || beforePieces[to] != '\0' ||
            afterPieces[from] != '\0' || afterPieces[to] != piece) return;
        for (uint8_t square = 0; square < 64U; ++square) {
            if (square != from && square != to && beforePieces[square] != afterPieces[square]) return;
        }
        if (ply != match) { duck = duckFrom; continue; }
        FenString fen;
        uint8_t ignoredDuck = game_history::INVALID_SQUARE;
        char actual = '\0';
        litch_max::UciMove move;
        litch_max::DuckChessMoveResult applied;
        game_history::Position expected;
        if (!game_history::DecodePosition(before, game_history::Variant::Classic, fen, ignoredDuck) ||
            !litch_max::TryGetFenPieceAtSquare(fen.CStr(), from, actual) || actual != piece ||
            !litch_max::TryFormatUciMove(from, to, '\0', move) ||
            !litch_max::TryApplyDuckMove(fen.CStr(), duckFrom, move.CStr(), applied) ||
            applied.capturedPieceValid ||
            !game_history::EncodePosition(applied.resultingFen.CStr(), game_history::Variant::Classic,
                                         game_history::INVALID_SQUARE, expected) ||
            !game_history::SamePositionAuthority(expected, at(n))) return;
        config.duckRepeatedFrom = from;
        config.duckRepeatedTo = to;
        return;
    }
    return;
}

void GamePersistenceCoordinator::FillChessKnowledgeContext(ThinkConfig& config) const {
    if (IsDuckGame()) {
        config.duckRepeatedFrom = config.duckRepeatedTo = 64U;
        if ((m_undoHistoryFieldCount % UNDO_HISTORY_FIELDS_PER_MOVE) != 0U) return;
        const uint16_t count = m_undoHistoryFieldCount / UNDO_HISTORY_FIELDS_PER_MOVE;
        if (count > UNDO_HISTORY_MOVE_CAPACITY || m_duckUndoMoveCount != count ||
            m_fenHistorySize != count + 1U || m_fenHistoryStart >= FEN_HISTORY_CAPACITY ||
            m_duckSquare >= 64U) return;
        game_history::Position current;
        if (!game_history::EncodePosition(m_cachedFen.CStr(), game_history::Variant::Classic,
                                          game_history::INVALID_SQUARE, current)) return;
        const DuckHistoryView history{m_fenHistory, m_undoHistoryFields, m_duckUndoFrom,
            m_duckUndoTo, count, m_fenHistoryStart, FEN_HISTORY_CAPACITY, m_fenHistorySize, m_duckSquare};
        FindRepeatedDuckMove(current, history, config);
        return;
    }
    config.buildRepetitionHistory = &GamePersistenceCoordinator::BuildClassicRepetitionHistory;
    config.repetitionHistoryContext = this;
    const uint8_t count = GetUndoHistoryMoveCount();
    const bool completeHistory = m_gameHistoryPersistence.valid &&
        m_gameHistoryPersistence.present && !m_gameHistoryPersistence.captureIncomplete &&
        m_gameHistoryPersistence.currentPly == count && m_undoBaseFen.Equals(INITIAL_FEN);
    // A guided FEN is an explicit clock source even when its line history is
    // intentionally empty. Ordinary incomplete imports remain unknown.
    bool knownClock = completeHistory || m_guidedImportedBranch;
    // Imported/truncated history may retain only part of a reversible run.
    // A retained real pawn move/capture establishes the actual count again.
    for (uint16_t field = 0U; field + UNDO_HISTORY_FIELDS_PER_MOVE <= m_undoHistoryFieldCount;
         field = static_cast<uint16_t>(field + UNDO_HISTORY_FIELDS_PER_MOVE)) {
        const uint8_t piece = m_undoHistoryFields[field + 1U];
        if (piece == 'p' || piece == 'P' || m_undoHistoryFields[field + 2U] != 0U) knownClock = true;
    }
    config.reversibleHalfmoves = knownClock ? m_halfmoveClockPlies : UINT16_MAX;
    if (!completeHistory || count > THINK_OPENING_MAX_PLIES) return;
    auto& prefix = config.openingPrefix;
    for (uint8_t ply = 0U; ply < count; ++ply) {
        const uint16_t field = static_cast<uint16_t>(ply) * UNDO_HISTORY_FIELDS_PER_MOVE;
        // This book has no promotion prefixes. Decline unsupported metadata
        // instead of reinterpreting raw undo storage into another authority.
        if (m_undoHistoryFields[field + 4U] != 0U) return;
        prefix.moves[ply].fromSquare = m_undoHistoryFields[field + 5U];
        prefix.moves[ply].toSquare = m_undoHistoryFields[field + 6U];
    }
    prefix.moveCount = count;
    prefix.fromCanonicalStart = true;
}

bool GamePersistenceCoordinator::BuildClassicRepetitionHistory(
    const void* const context,
    litch_max::classic_chess::RepetitionHistory& out,
    const size_t maxKeys) {
    out.Clear();
    if (context == nullptr ||
        maxKeys > litch_max::classic_chess::RepetitionHistory::CAPACITY)
        return false;
    return static_cast<const GamePersistenceCoordinator*>(context)
        ->CopyClassicRepetitionHistory(out, maxKeys);
}

bool GamePersistenceCoordinator::CopyClassicRepetitionHistory(
    litch_max::classic_chess::RepetitionHistory& out,
    const size_t maxKeys) const {
    out.Clear();
    if (IsDuckGame() || maxKeys == 0U ||
        (m_undoHistoryFieldCount % UNDO_HISTORY_FIELDS_PER_MOVE) != 0U)
        return false;
    const uint16_t count = static_cast<uint16_t>(
        m_undoHistoryFieldCount / UNDO_HISTORY_FIELDS_PER_MOVE);
    if (count > UNDO_HISTORY_MOVE_CAPACITY ||
        m_fenHistorySize != count + 1U ||
        m_fenHistorySize > FEN_HISTORY_CAPACITY ||
        m_fenHistoryStart >= FEN_HISTORY_CAPACITY)
        return false;
    const auto at = [&](const uint16_t ordinal) -> const game_history::Position& {
        const uint8_t index = static_cast<uint8_t>(
            (m_fenHistoryStart + ordinal) % FEN_HISTORY_CAPACITY);
        return m_fenHistory[index];
    };
    game_history::Position current;
    if (!game_history::EncodePosition(m_cachedFen.CStr(), game_history::Variant::Classic,
                                      game_history::INVALID_SQUARE, current) ||
        !game_history::SamePositionAuthority(current, at(count)))
        return false;

    uint16_t start = count > maxKeys
        ? static_cast<uint16_t>(count - maxKeys) : 0U;
    for (uint16_t remaining = count; remaining > start; --remaining) {
        const uint16_t ply = static_cast<uint16_t>(remaining - 1U);
        const uint16_t field = static_cast<uint16_t>(ply * UNDO_HISTORY_FIELDS_PER_MOVE);
        const uint8_t side = m_undoHistoryFields[field];
        const char moved = static_cast<char>(m_undoHistoryFields[field + 1U]);
        const char captured = static_cast<char>(m_undoHistoryFields[field + 2U]);
        const uint8_t capturedSquare = m_undoHistoryFields[field + 3U];
        const char promoted = static_cast<char>(m_undoHistoryFields[field + 4U]);
        const uint8_t from = m_undoHistoryFields[field + 5U];
        const uint8_t to = m_undoHistoryFields[field + 6U];
        if (side > 1U || from >= 64U || to >= 64U || from == to ||
            (captured == '\0' ? capturedSquare != 255U : capturedSquare >= 64U))
            return false;
        const bool white = side == 0U;
        if ((white && (moved < 'A' || moved > 'Z')) ||
            (!white && (moved < 'a' || moved > 'z')))
            return false;
        const char type = moved >= 'a' ? static_cast<char>(moved - ('a' - 'A')) : moved;
        const bool pawn = type == 'P';
        if (type != 'P' && type != 'N' && type != 'B' &&
            type != 'R' && type != 'Q' && type != 'K')
            return false;
        if (promoted != '\0' &&
            (!pawn || (promoted != 'Q' && promoted != 'R' && promoted != 'B' &&
                       promoted != 'N' && promoted != 'q' && promoted != 'r' &&
                       promoted != 'b' && promoted != 'n')))
            return false;
        if (pawn || captured != '\0') {
            start = static_cast<uint16_t>(ply + 1U);
            break;
        }
    }
    for (uint16_t ordinal = start; ordinal < count; ++ordinal) {
        FenString fen;
        const uint8_t index = static_cast<uint8_t>(
            (m_fenHistoryStart + ordinal) % FEN_HISTORY_CAPACITY);
        uint64_t key = 0U;
        if (!ReadFenHistory(index, fen) ||
            !litch_max::classic_chess::TryRepetitionKey(fen.CStr(), key) ||
            !out.AddKey(key)) {
            out.Clear();
            return false;
        }
    }
    return true;
}

ThinkConfig GamePersistenceCoordinator::MakeHintThinkConfig() const {
    ThinkConfig config = MakeThinkConfigForVsCpuLevel(11U, 1U);
    constexpr uint32_t ANALYSIS_WINDOW_MS = 90000U;
    const uint32_t elapsed = IsCurrentHintAnalysisPosition() && m_hintInitialWindow.Started()
        ? m_hintInitialWindow.ElapsedMs() : 0U;
    config.maxThinkMs = elapsed < ANALYSIS_WINDOW_MS
        ? ANALYSIS_WINDOW_MS - elapsed : 1U;
    config.continuousAnalysis = true;
    config.minimumCalculationMs = 500U;
    config.maxNodes = 0U;
    config.maxDepth = 0U;
    FillChessKnowledgeContext(config);
    return config;
}

uint8_t GamePersistenceCoordinator::NextHintDifficulty() const {
    constexpr uint32_t ANALYSIS_WINDOW_MS = 90000U;
    if (HasAcceptedConnectedHint() && !(m_coachingHintActive && !IsDuckGame())) return 0U;
    if (!IsCurrentHintAnalysisPosition()) {
        return 11U;
    }
    if (m_hintCompletedDifficulty != 0U ||
        (m_hintInitialWindow.Started() &&
         m_hintInitialWindow.HasElapsed(ANALYSIS_WINDOW_MS))) {
        return 0U;
    }
    return 11U;
}

bool GamePersistenceCoordinator::IsCurrentHintAnalysisPosition() const {
    return m_hintAnalysisFen.Equals(m_cachedFen.View()) &&
           m_hintAnalysisDuckSquare == (IsDuckGame() ? m_duckSquare : INVALID_DUCK_SQUARE);
}

void GamePersistenceCoordinator::BeginHintSearch(ThinkConfig& config) {
    if (!IsCurrentHintAnalysisPosition()) {
        m_hintAnalysisFen = m_cachedFen;
        m_hintAnalysisDuckSquare = IsDuckGame() ? m_duckSquare : INVALID_DUCK_SQUARE;
        m_hintInitialWindow = fxc::ElapsedTime{};
        m_hintCompletedDifficulty = 0U;
        m_hintCalculatedMs = 0U;
        m_hintScannedNodes = 0U;
        m_lastHintThinkStatsValid = false;
        m_lastHintThinkBestUci.Clear();
    }
    if (!m_hintInitialWindow.Started()) {
        m_hintInitialWindow.Reset();
    }
    BeginThinkDiagnostics(config, ThinkRequestKind::Hint);
    m_hintSearchElapsed.Reset();
    m_hintThinkDifficulty = config.difficulty;
    m_hintThinkAutomatic = m_coachingHintActive;
    config.candidateObserver = ThinkWorker().PrepareCandidateObserver();
    config.progressObserver = ThinkWorker().PrepareProgressObserver(true);
}

bool GamePersistenceCoordinator::HasCachedHintForCurrentPosition() const {
    if (IsDuckGame()) {
        return m_duckHintTurnValid && m_duckHintFen.Equals(m_cachedFen.View()) &&
               m_duckHintSquare == m_duckSquare;
    }
    uint8_t from = 64U;
    uint8_t to = 64U;
    return TryGetCachedHintMoveForCurrentPosition(from, to);
}

void GamePersistenceCoordinator::SetCoachingHintActive(const bool active) {
    if (m_coachingHintActive == active) {
        return;
    }
    m_coachingHintActive = active;
    if (!active && m_hintThinking && HasAcceptedConnectedHint()) m_connectedHintCleanupPending = true;
    if (active) CancelPonder(true);
    const bool haveHint = HasCachedHintForCurrentPosition();
    if (!haveHint) {
        ResetHintRetry();
    }
    // Visibility changes reuse the same background analysis.
}

void GamePersistenceCoordinator::RequestCancelAllThinking() {
    CancelConnectedHint();
    m_connectedManualHintPending = false;
    CancelPonder(true);
    StopBenchmark();
    RetireThinkDiagnostics(ThinkRequestKind::Cpu);
    RetireThinkDiagnostics(ThinkRequestKind::Hint);
    m_cpuRetryElapsed = fxc::ElapsedTime{};
    m_cpuThinkingEstimate.Clear();
    m_stateMachine.SetCpuThinkingActive(false);
    m_stateMachine.SetHintThinkingActive(false);
    m_stateMachine.SetHintDisplayRequested(false);
    m_stateMachine.ClearHintMove();

    m_hintPendingStart = false;
    ResetHintRetry();

    m_cancelAllThinkingRequested = true;
    if (m_vsCpuThinking || m_hintThinking) {
        m_engine.CancelThink();
    }
}

void GamePersistenceCoordinator::BeginCpuThinking(const ThinkConfig& config) {
    m_cpuThinkingEstimate.Start(
        m_engineDerived.sideToMove == SideToMove::White ? 'w' : 'b',
        config.maxNodes, config.maxThinkMs);
    m_vsCpuThinking = true;
    m_stateMachine.SetCpuThinkingActive(true);
}

void GamePersistenceCoordinator::UpdateCpuThinkingPresentation() {
    if (m_vsCpuThinking) {
        m_cpuThinkingEstimate.Update(
            UsesAsyncThinkWorker() ? ThinkWorker().PublishedNodeCount() : 0U);
    }
}

CpuThinkingPresentation GamePersistenceCoordinator::GetCpuThinkingPresentation() const {
    if (!m_stateMachine.IsCpuThinkingActive() || m_cancelCpuWorkRequested || m_cancelAllThinkingRequested ||
        HasClockTerminalOutcome() || m_variantOutcome.IsTerminal()) return {};
    if (!m_vsCpuThinking) {
        if (!m_connectedRequestActive || m_connectedPurpose != 2U) return {};
        const char side = m_engineDerived.sideToMove == SideToMove::White ? 'w' : 'b';
        return {side, static_cast<uint32_t>(fxc::Millis() - m_connectedRequestAtMs) / 500U, 0U};
    }
    CpuThinkingPresentation out = m_cpuThinkingEstimate.Snapshot();
    if (!UsesAsyncThinkWorker() || ThinkWorker().PublishedNodeCount() == 0U) {
        out.remainingSeconds = 0U;
    }
    return out;
}

} // namespace modules
