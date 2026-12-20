import 'dart:async';

import 'package:flutter/widgets.dart';

import '../controllers/game_resume_controller.dart';
import '../services/litch_ble_service.dart';

class GameResumeScope extends InheritedWidget {
  const GameResumeScope({
    super.key,
    required this.controller,
    this.bleService,
    required super.child,
  });
  final GameResumeController controller;
  final LitchBleService? bleService;
  static GameResumeScope? maybeOf(BuildContext context) =>
      context.dependOnInheritedWidgetOfExactType<GameResumeScope>();
  @override
  bool updateShouldNotify(GameResumeScope oldWidget) =>
      !identical(controller, oldWidget.controller) ||
      !identical(bleService, oldWidget.bleService);
}

/// Play and position setup use the same current owner's piece-check status.
/// Observing a new link only queries the board; an explicit action resumes play.
mixin GameResumeView<T extends StatefulWidget>
    on State<T>, WidgetsBindingObserver {
  GameResumeController? resumeController;
  LitchBleService? resumeBoard;
  int? _checkedSession;
  bool _refreshQueued = false;
  bool _visible = false;
  bool _wasInBackground = false;
  final _subscriptions = <StreamSubscription<dynamic>>[];

  int? get readyResumeSession {
    final board = resumeBoard;
    if (board == null) return 0;
    final id = board.connectedId;
    return id != null &&
            board.isConnected &&
            board.productReady &&
            !board.deviceCapabilities(id).recoveryOnly
        ? board.connectionSessionToken
        : null;
  }

  GameResumeBoardState? get visibleResumeState {
    final state = resumeController?.state;
    final board = resumeBoard;
    if (board == null || state == null) return state;
    final session = readyResumeSession;
    if (session != null &&
        session == _checkedSession &&
        state.connectionEpoch == session) {
      return state;
    }
    return GameResumeBoardState(
      phase: board.isConnected
          ? GameResumePhase.unknown
          : GameResumePhase.disconnected,
    );
  }

  bool get _needsRefresh {
    final lifecycle = WidgetsBinding.instance.lifecycleState;
    return _visible &&
        (lifecycle == null || lifecycle == AppLifecycleState.resumed) &&
        resumeController?.busy == false &&
        readyResumeSession != null &&
        readyResumeSession != _checkedSession;
  }

  void _scheduleRefresh() {
    if (_refreshQueued || !_needsRefresh) return;
    _refreshQueued = true;
    scheduleMicrotask(() {
      _refreshQueued = false;
      if (!mounted || !_needsRefresh) return;
      _checkedSession = readyResumeSession;
      unawaited(resumeController!.refresh());
    });
  }

  @protected
  void onResumeStateChanged() {}

  void _changed() {
    if (!mounted) return;
    setState(onResumeStateChanged);
    _scheduleRefresh();
  }

  @override
  void initState() {
    super.initState();
    WidgetsBinding.instance.addObserver(this);
  }

  @override
  void didChangeAppLifecycleState(AppLifecycleState state) {
    super.didChangeAppLifecycleState(state);
    if (state == AppLifecycleState.paused ||
        state == AppLifecycleState.hidden) {
      _wasInBackground = true;
    } else if (state == AppLifecycleState.resumed && _wasInBackground) {
      _wasInBackground = false;
      _checkedSession = null;
      _scheduleRefresh();
    }
  }

  @override
  void didChangeDependencies() {
    super.didChangeDependencies();
    _visible = ModalRoute.isCurrentOf(context) ?? true;
    final scope = GameResumeScope.maybeOf(context);
    if (!identical(scope?.controller, resumeController)) {
      resumeController?.removeListener(_changed);
      resumeController = scope?.controller;
      resumeController?.addListener(_changed);
      _checkedSession = null;
    }
    final board = scope?.bleService;
    if (!identical(board, resumeBoard)) {
      for (final sub in _subscriptions) {
        unawaited(sub.cancel());
      }
      _subscriptions.clear();
      resumeBoard = board;
      _checkedSession = null;
      if (board != null) {
        void connectionChanged(bool ready) {
          if (!mounted || !identical(board, resumeBoard)) return;
          if (!ready || readyResumeSession != _checkedSession) {
            _checkedSession = null;
          }
          _changed();
        }

        _subscriptions.addAll([
          board.connectionStream.listen(
            (_) => connectionChanged(board.productReady),
          ),
          board.productReadinessStream.listen(connectionChanged),
        ]);
      }
    }
    _scheduleRefresh();
  }

  @override
  void dispose() {
    WidgetsBinding.instance.removeObserver(this);
    resumeController?.removeListener(_changed);
    for (final sub in _subscriptions) {
      unawaited(sub.cancel());
    }
    super.dispose();
  }
}
