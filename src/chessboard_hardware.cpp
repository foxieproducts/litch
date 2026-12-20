#include "hardware/chessboard_hardware.hpp"

#include "foxie_embedded/millis.hpp"
#include "runtime/interaction_domain_types.hpp"
#include "runtime/square_mapping.hpp"

namespace hardware {

void ChessboardHardware::QueuePendingSensorChanges() {
    modules::SquareDelta delta;

    while (m_boardInput.TryReadDelta(delta)) {
        const uint8_t logicalSquare = runtime::MapSquareIndex(delta.square, m_flipSides);
        (void)m_sensorChangeQueue.Enqueue(runtime::SensorChangeEvent{
            .tMs = fxe::Millis(),
            .rawSquare = delta.square,
            .logicalSquare = logicalSquare,
            .nowOccupied = delta.nowOccupied,
        });
    }
}

void ChessboardHardware::DispatchQueuedSensorChanges(runtime::InteractionDispatcher& dispatcher
#ifdef LITCH_TRACE
                                                     ,
                                                     trace::TraceRecorder* recorder
#endif
) {
    runtime::SensorChangeEvent sensorEvent;
    while (m_sensorChangeQueue.TryDequeue(sensorEvent)) {
#ifdef LITCH_TRACE
        if (recorder) {
            // Record raw square (pre flip-sides) so replay can apply settings.
            recorder->RecordSensorDelta(sensorEvent.rawSquare, sensorEvent.nowOccupied);
        }
#endif

        // This remains the current ingress seam for physical board events.
        // Queue first so capture order is explicit before game dispatch.
        dispatcher.DispatchSensorChange(sensorEvent);
        ++m_sensorChangeCount;

        const uint64_t mask = (1ULL << sensorEvent.logicalSquare);
        const uint64_t rawMask = (1ULL << sensorEvent.rawSquare);
        if (sensorEvent.nowOccupied) {
            m_occ64 |= mask;
            m_rawOcc64 |= rawMask;
        } else {
            m_occ64 &= ~mask;
            m_rawOcc64 &= ~rawMask;
        }
    }
}

modules::BoardScanAttemptResult ChessboardHardware::CaptureScanAttempt() {
    if (!m_boardInput.SupportsAtomicObservations()) {
        return {};
    }
    if (MoveConfirmationScanDue()) m_boardInput.RequestFreshScan();
    const auto attempt = m_boardInput.CaptureScanAttempt();
    if (attempt.status == modules::BoardScanAttemptStatus::Failed) m_confirmationSince = {};
    return attempt;
}

bool ChessboardHardware::AcceptAndDispatchScan(
    const modules::BoardScanAttemptResult& result,
    runtime::InteractionDispatcher& dispatcher,
    const ObservationDispatchMode mode
#ifdef LITCH_TRACE
    ,
    trace::TraceRecorder* recorder
#endif
) {
    if (result.status != modules::BoardScanAttemptStatus::Succeeded) {
        return false;
    }

    const uint64_t rawChangedMask = result.rawOccupiedMask ^ m_rawOcc64;
    if (mode == ObservationDispatchMode::DebouncedMoves && rawChangedMask != 0U) {
        if (!m_confirmationSince.Started() || m_confirmationRaw != result.rawOccupiedMask) {
            m_confirmationRaw = result.rawOccupiedMask;
            m_confirmationSince.Reset();
            return false;
        }
        if (!MoveConfirmationScanDue()) return false;
    } else {
        m_confirmationSince = {};
    }
    const uint64_t occupiedMask = runtime::MapSquareMask(
        result.rawOccupiedMask, m_flipSides);
    const uint64_t changedMask = occupiedMask ^ m_occ64;
    if (changedMask == 0ULL &&
        mode != ObservationDispatchMode::Always) {
        return false;
    }

    const uint32_t observationSequence = m_observationSequence + 1U;
    const runtime::BoardObservationEvent observation{
        .tMs = fxe::Millis(),
        .sequence = observationSequence,
        .changedMask = changedMask,
        .occupiedMask = occupiedMask,
    };
    uint8_t deferredDuckDestination = runtime::CHESS_INTERACTION_INVALID_SQUARE;
    const uint32_t eventSequence =
        mode == ObservationDispatchMode::Always
            ? dispatcher.DispatchBoardResynchronization(observation)
            : dispatcher.DispatchBoardObservation(observation, &deferredDuckDestination);
    if (eventSequence == 0U) {
        return false;
    }
    m_confirmationSince = {};
    m_observationSequence = observationSequence;

#ifdef LITCH_TRACE
    if (recorder && mode != ObservationDispatchMode::Always) {
        // Trace has no runtime-health/resync record yet. Recording this as an
        // ordinary observation would replay it through move inference and
        // misrepresent the correction-only recovery authority.
        recorder->RecordBoardObservation(rawChangedMask,
                                         result.rawOccupiedMask,
                                         eventSequence,
            deferredDuckDestination < 64U
                ? runtime::MapSquareIndex(deferredDuckDestination, m_flipSides)
                : runtime::CHESS_INTERACTION_INVALID_SQUARE);
        const runtime::GameStateMachine& stateMachine =
            dispatcher.GetStateMachine();
        recorder->RecordCheckpointInteraction(
            stateMachine.GetChessInteractionModel(),
            stateMachine.GetInteractionInvariantStatus());
    }
#endif

    m_sensorChangeCount += static_cast<uint32_t>(__builtin_popcountll(changedMask));
    m_rawOcc64 = result.rawOccupiedMask;
    m_occ64 = occupiedMask;
    return true;
}

void ChessboardHardware::PollAndDispatch(runtime::InteractionDispatcher& dispatcher
#ifdef LITCH_TRACE
                                         ,
                                         trace::TraceRecorder* recorder
#endif
) {
    if (m_boardInput.SupportsAtomicObservations()) {
        const modules::BoardScanAttemptResult result = CaptureScanAttempt();
        (void)AcceptAndDispatchScan(
            result,
            dispatcher,
            !dispatcher.GetStateMachine().IsPlacementModeActive() &&
                    dispatcher.GetStateMachine().UsesInstantMoveConfirmation()
                ? ObservationDispatchMode::DebouncedMoves : ObservationDispatchMode::ChangedOnly
#ifdef LITCH_TRACE
            ,
            recorder
#endif
        );
        return;
    }

    QueuePendingSensorChanges();
    DispatchQueuedSensorChanges(dispatcher
#ifdef LITCH_TRACE
                                ,
                                recorder
#endif
    );
}

void ChessboardHardware::PollAndDispatch(runtime::GameStateMachine& sm
#ifdef LITCH_TRACE
                                         ,
                                         trace::TraceRecorder* recorder
#endif
) {
    runtime::InteractionDispatcher dispatcher(sm);
    PollAndDispatch(dispatcher
#ifdef LITCH_TRACE
                    ,
                    recorder
#endif
    );
}

} // namespace hardware
