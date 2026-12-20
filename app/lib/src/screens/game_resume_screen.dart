import 'dart:async';

import 'package:flutter/material.dart';

import '../controllers/game_resume_controller.dart';
import '../localization/litch_strings.dart';
import '../localization/presentation_strings.dart';
import '../models/game_archive.dart';
import '../models/game_resume_position.dart';
import '../models/home_board_snapshot.dart';
import '../services/litch_ble_service.dart';
import '../widgets/compact_controls.dart';
import '../widgets/game_resume_scope.dart';
import '../widgets/home_chessboard.dart';
import 'post_game_review_screen.dart';

class GameResumeScreen extends StatefulWidget {
  const GameResumeScreen({
    super.key,
    required this.position,
    this.returnToPlay = false,
  });
  final GameResumePosition position;
  final bool returnToPlay;
  @override
  State<GameResumeScreen> createState() => _GameResumeScreenState();
}

class _GameResumeScreenState extends State<GameResumeScreen>
    with WidgetsBindingObserver, GameResumeView<GameResumeScreen> {
  LitchBleService? _settingsBoard;
  final _settingsSubscriptions = <StreamSubscription<dynamic>>[];

  HomeBoardSnapshot _boardView(
    GameResumePosition selected,
    GameResumePhase? phase,
  ) {
    final board = resumeBoard;
    if (board == null ||
        !board.isConnected ||
        board.connectedId == null ||
        !board.productReady ||
        phase == GameResumePhase.disconnected ||
        phase == GameResumePhase.unknown ||
        phase == GameResumePhase.unavailable ||
        phase == GameResumePhase.failed) {
      return selected.snapshot;
    }
    final first = board.latestSettingValue('GAME_FIRST_PLAYER');
    final rotation = board.latestSettingValue('BOARD_ROTATE');
    final bool? rotated = switch (rotation) {
      true || 1 || '1' => true,
      false || 0 || '0' => false,
      _ => board.latestHomeState?.physicalStatus.rotated,
    };
    final int? player = switch (first) {
      1 || '1' => 1,
      2 || '2' => 2,
      _ => null,
    };
    if (rotated == null || player == null) {
      return selected.snapshot;
    }
    int? wheel(String canonical, String legacy) {
      final value =
          board.latestSettingValue(canonical) ??
          board.latestSettingValue(legacy);
      return value is int && value >= 0 && value <= 255 ? value : null;
    }

    final p1 = wheel('P1_END_PIECE_WHEEL', 'P1_PIECE_WHEEL');
    final p2 = wheel('P2_END_PIECE_WHEEL', 'P2_PIECE_WHEEL');
    return selected.snapshot.copyWith(
      physicalStatus: HomePhysicalBoardStatus(
        rotated: rotated,
        p1AtOppositeEnd: player == 2,
      ),
      p1PieceWheel: p1,
      p2PieceWheel: p2,
      playerColorsConfirmed: p1 != null && p2 != null,
    );
  }

  bool _identities = false;
  GameResumePhase? _lastPhase;

  @override
  void didChangeDependencies() {
    super.didChangeDependencies();
    if (identical(_settingsBoard, resumeBoard)) return;
    for (final sub in _settingsSubscriptions) {
      unawaited(sub.cancel());
    }
    _settingsSubscriptions.clear();
    _settingsBoard = resumeBoard;
    if (resumeBoard case final board?) {
      void changed(dynamic _) {
        if (mounted) setState(() {});
      }

      _settingsSubscriptions.addAll([
        board.settingsChangedStream.listen(changed),
        board.homeStateStream.listen(changed),
      ]);
    }
  }

  @override
  void onResumeStateChanged() {
    final state = visibleResumeState;
    if (widget.returnToPlay &&
        state?.phase == GameResumePhase.idle &&
        state?.reason == 0 &&
        state?.requestId == _lastRequest &&
        readyResumeSession == _lastSession &&
        (_lastPhase == GameResumePhase.reconcile ||
            _lastPhase == GameResumePhase.saving)) {
      WidgetsBinding.instance.addPostFrameCallback((_) {
        if (mounted &&
            visibleResumeState?.phase == GameResumePhase.idle &&
            ModalRoute.isCurrentOf(context) == true) {
          Navigator.of(context).maybePop();
        }
      });
    }
    if (state?.phase != _lastPhase ||
        state?.occupancyMatches != true ||
        state?.requestId != _lastRequest ||
        readyResumeSession != _lastSession) {
      _identities = false;
    }
    _lastPhase = state?.phase;
    _lastRequest = state?.requestId;
    _lastSession = readyResumeSession;
  }

  int? _lastRequest;
  int? _lastSession;

  @override
  void dispose() {
    for (final subscription in _settingsSubscriptions) {
      unawaited(subscription.cancel());
    }
    // Leaving a route does not cancel or commit board-owned setup.
    super.dispose();
  }

  Future<bool> _confirmReplacement() async {
    final before = visibleResumeState;
    final session = readyResumeSession;
    final controller = resumeController;
    if (before == null || session == null || controller == null) return false;
    final strings = litchStrings(context);
    final accepted = await showDialog<bool>(
      context: context,
      builder: (context) => AlertDialog(
        title: Text(strings.resumeReplaceTitle),
        content: Text(
          widget.position.source == null
              ? strings.resumeFenReplaceBody
              : strings.resumeReplaceBody,
        ),
        actions: [
          TextButton(
            onPressed: () => Navigator.pop(context, false),
            child: Text(strings.cancelAction),
          ),
          FilledButton(
            key: const ValueKey('resume-replace-confirm'),
            onPressed: () => Navigator.pop(context, true),
            child: Text(strings.resumeStart),
          ),
        ],
      ),
    );
    return mounted &&
        accepted == true &&
        identical(controller, resumeController) &&
        session == readyResumeSession &&
        ModalRoute.isCurrentOf(context) == true &&
        visibleResumeState?.phase == before.phase &&
        visibleResumeState?.requestId == before.requestId;
  }

  Future<void> _prepare({bool alreadyPrepared = false}) async {
    final controller = resumeController;
    if (controller == null || readyResumeSession == null) return;
    final automatic = visibleResumeState?.automaticPlacement == true;
    if (automatic && !await _confirmReplacement()) return;
    if (alreadyPrepared) {
      await controller.beginPrepared(automatic: automatic);
    } else {
      await controller.prepare(widget.position, automatic: automatic);
    }
  }

  Future<void> _start() async {
    final controller = resumeController;
    if (controller == null || !controller.canCommit || !_identities) return;
    if (await _confirmReplacement()) {
      await controller.commit(identitiesConfirmed: _identities);
    }
  }

  @override
  Widget build(BuildContext context) {
    final strings = litchStrings(context);
    final controller = resumeController;
    final state = visibleResumeState;
    final returning = state?.phase == GameResumePhase.reconcile;
    final held = controller?.displayedPosition;
    final selectedRequest =
        held != null && held.sameStartingPoint(widget.position);
    final other =
        (state?.pending == true && controller?.ownsState != true) ||
        controller?.hasPendingIntent == true &&
            !returning &&
            held != null &&
            !selectedRequest;
    final selected = returning || other ? held : widget.position;
    final terminal = selected?.terminalOutcome;
    final preparing =
        controller?.ownsState == true &&
        state?.phase == GameResumePhase.prepared;
    final settingUp =
        controller?.ownsState == true && state?.phase == GameResumePhase.setup;
    final idle =
        state?.phase == GameResumePhase.idle ||
        state?.phase == GameResumePhase.committed ||
        state?.phase == GameResumePhase.cancelled;
    final status = other
        ? strings.resumeOtherSetup
        : state?.suspended == true
        ? strings.resumeSuspended
        : switch (state?.phase) {
            null || GameResumePhase.disconnected => strings.resumeConnect,
            GameResumePhase.unavailable => strings.resumeUnavailable,
            GameResumePhase.unknown ||
            GameResumePhase.failed => strings.resumeUncertain,
            GameResumePhase.committed
                when selectedRequest && controller!.ownsState =>
              strings.resumeStarted,
            GameResumePhase.cancelled
                when selectedRequest && controller!.ownsState =>
              strings.resumeCancelled,
            GameResumePhase.setup || GameResumePhase.reconcile =>
              state!.occupancyMatches
                  ? (state.automaticPlacement ? strings.resumeChecking : strings.resumeOccupancyReady)
                  : strings.resumeOccupancyWaiting,
            GameResumePhase.saving => strings.resumeChecking,
            _ => null,
          };
    return Scaffold(
      appBar: LitchCompactAppBar(
        child: AppBar(title: Text(strings.resumeSetupTitle)),
      ),
      body: SafeArea(
        child: SingleChildScrollView(
          key: const ValueKey('resume-scroll'),
          padding: const EdgeInsets.all(16),
          child: Center(
            child: ConstrainedBox(
              constraints: const BoxConstraints(maxWidth: 620),
              child: Column(
                crossAxisAlignment: CrossAxisAlignment.stretch,
                children: [
                  Text(
                    returning
                        ? strings.resumePreviousGame
                        : widget.position.source == null
                        ? strings.resumeFenIntro
                        : strings.resumeIntro,
                  ),
                  const SizedBox(height: 8),
                  if (!returning)
                    Text(
                      widget.position.source == null
                          ? strings.resumeFenHistory
                          : strings.resumeNewHistory,
                    ),
                  if (widget.position.sourceArchive case final archive?)
                    TextButton(
                      onPressed: () => Navigator.of(context).push(
                        MaterialPageRoute<void>(
                          builder: (_) =>
                              PostGameReviewScreen(archive: archive),
                        ),
                      ),
                      child: Text(
                        '${strings.resumeReviewOriginal} · ${widget.position.source!.sourcePly}',
                      ),
                    ),
                  if (selected != null) ...[
                    const SizedBox(height: 12),
                    Text(
                      strings.reviewSideToMove(
                        selected.chess.sideToMove == HomeSide.white
                            ? strings.reviewWhite
                            : strings.reviewBlack,
                      ),
                    ),
                    if (terminal != null)
                      Text(switch (terminal) {
                        GameOutcome.checkmate => strings.gameCheckmate,
                        GameOutcome.draw => strings.gameDraw,
                        GameOutcome.kingCaptured => strings.gameKingCaptured,
                        _ => '',
                      }, key: const ValueKey('resume-terminal')),
                    HomeChessboard(
                      isPositionSetup: true,
                      snapshot: _boardView(selected, state?.phase),
                      showCoordinates: true,
                    ),
                    const SizedBox(height: 12),
                    SelectableText(
                      selected.position.fen,
                      key: const ValueKey('resume-fen'),
                    ),
                  ],
                  const SizedBox(height: 16),
                  if (status != null)
                    Semantics(
                      liveRegion: true,
                      child: Text(status, key: const ValueKey('resume-status')),
                    ),
                  if (state?.reason != null && state!.reason != 0)
                    Text(
                      state.reason == 8
                          ? strings.resumeUnavailable
                          : strings.resumeActionRefused,
                    ),
                  if (controller?.busy == true) const LinearProgressIndicator(),
                  const SizedBox(height: 8),
                  OutlinedButton.icon(
                    key: const ValueKey('resume-refresh'),
                    onPressed: controller == null ||
                            controller.busy ||
                            readyResumeSession == null
                        ? null
                        : controller.refresh,
                    icon: const Icon(Icons.refresh),
                    label: Text(strings.resumeRefresh),
                  ),
                  if (other && held != null)
                    OutlinedButton(
                      onPressed: () => Navigator.of(context).pushReplacement(
                        MaterialPageRoute<void>(
                          builder: (_) => GameResumeScreen(position: held),
                        ),
                      ),
                      child: Text(strings.resumeReturnSetup),
                    ),
                  if (!other &&
                      controller != null &&
                      idle &&
                      !controller.hasPendingIntent)
                    FilledButton(
                      key: const ValueKey('resume-prepare'),
                      onPressed: controller.busy
                          ? null
                          : _prepare,
                      child: Text(strings.resumePrepare),
                    ),
                  if (!other && preparing)
                    FilledButton(
                      onPressed: controller!.busy
                          ? null
                          : () => _prepare(alreadyPrepared: true),
                      child: Text(strings.resumePrepare),
                    ),
                  if (!other &&
                      (settingUp || returning) &&
                      selected != null) ...[
                    const SizedBox(height: 16),
                    Text(state!.automaticPlacement ? strings.resumeArrangeAuto : strings.resumeArrange),
                    for (final piece in selected.chess.pieces.entries)
                      Text(
                        '${algebraicSquare(piece.key)} — ${localizedPieceName(strings, piece.value, includePlayer: false)}',
                      ),
                    if (selected.position.duckSquare != null)
                      Text(
                        '${algebraicSquare(selected.position.duckSquare!)} — ${strings.duckPiece}',
                      ),
                    if (!state.automaticPlacement) ...[CheckboxListTile(
                      key: const ValueKey('resume-identity-check'),
                      value: _identities,
                      contentPadding: EdgeInsets.zero,
                      onChanged:
                          controller!.busy ||
                              state.suspended ||
                              !state.occupancyMatches
                          ? null
                          : (value) =>
                                setState(() => _identities = value == true),
                      title: Text(strings.resumeIdentityCheck),
                    ),
                    FilledButton(
                      key: const ValueKey('resume-start'),
                      onPressed: !_identities || controller.busy
                          ? null
                          : returning
                          ? (controller.canConfirmReturn
                                ? () => controller.confirmReturn(
                                    identitiesConfirmed: _identities,
                                  )
                                : null)
                          : (controller.canCommit ? _start : null),
                      child: Text(
                        returning
                            ? strings.resumePreviousGame
                            : strings.resumeStart,
                      ),
                    ),
                    ],
                  ],
                  if (state?.pending == true ||
                      (state?.phase == GameResumePhase.idle &&
                          controller?.requestId != null))
                    TextButton(
                      key: const ValueKey('resume-cancel'),
                      onPressed: controller!.busy ? null : controller.cancel,
                      child: Text(strings.resumeCancelSetup),
                    ),
                  if (state?.phase == GameResumePhase.craft)
                    FilledButton(
                      onPressed: controller!.busy
                          ? null
                          : controller.returnFromCraft,
                      child: Text(strings.resumeReturnSetup),
                    ),

                ],
              ),
            ),
          ),
        ),
      ),
    );
  }
}

class ResumePositionButton extends StatelessWidget {
  const ResumePositionButton({super.key, required this.position});
  final GameResumePosition Function() position;
  @override
  Widget build(BuildContext context) => FilledButton.icon(
    key: const ValueKey('resume-position'),
    icon: const Icon(Icons.play_circle_outline),
    label: Text(litchStrings(context).resumePosition),
    onPressed: () {
      try {
        final target = position();
        Navigator.of(context).push(
          MaterialPageRoute<void>(
            builder: (_) => GameResumeScreen(position: target),
          ),
        );
      } on FormatException {
        ScaffoldMessenger.of(context).showSnackBar(
          SnackBar(content: Text(litchStrings(context).fenPreviewInvalid)),
        );
      }
    },
  );
}
