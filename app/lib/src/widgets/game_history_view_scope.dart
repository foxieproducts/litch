import 'package:flutter/widgets.dart';

import '../services/physical_game_history_ingestion.dart';

/// Shares the app-owned board history transfer with Games and Review routes.
class GameHistoryViewScope extends InheritedWidget {
  const GameHistoryViewScope({
    super.key,
    required this.ingestion,
    required super.child,
  });

  final PhysicalGameHistoryIngestion? ingestion;

  static PhysicalGameHistoryIngestion? of(BuildContext context) => context
      .dependOnInheritedWidgetOfExactType<GameHistoryViewScope>()
      ?.ingestion;

  @override
  bool updateShouldNotify(GameHistoryViewScope oldWidget) =>
      !identical(ingestion, oldWidget.ingestion);
}

mixin BoardHistoryView<T extends StatefulWidget> on State<T> {
  PhysicalGameHistoryIngestion? _ingestion;

  @override
  void didChangeDependencies() {
    super.didChangeDependencies();
    final next = (ModalRoute.isCurrentOf(context) ?? true)
        ? GameHistoryViewScope.of(context)
        : null;
    if (identical(next, _ingestion)) return;
    _ingestion?.closeHistoryView();
    _ingestion = next;
    next?.openHistoryView();
  }

  @override
  void dispose() {
    _ingestion?.closeHistoryView();
    super.dispose();
  }
}
