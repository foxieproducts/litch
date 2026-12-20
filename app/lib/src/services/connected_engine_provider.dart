/// Board-selected work executed asynchronously by an available phone engine.
abstract interface class ConnectedEngineProvider {
  bool get isAvailable;

  ConnectedEngineSearch start(ConnectedEngineRequest request);
}

abstract interface class ConnectedEngineSearch {
  /// Null means no usable result. Cancellation must also settle this future.
  Future<ConnectedEngineResult?> get result;

  /// Cancels this search without blocking the caller or cancelling newer work.
  void cancel();
}

/// Optional native capability. Older providers keep using the one-result protocol.
abstract interface class ProgressiveConnectedEngineProvider
    implements ConnectedEngineProvider {
  bool get supportsProgressive;
}

abstract interface class ProgressiveConnectedEngineSearch
    implements ConnectedEngineSearch {
  /// Scored, completed search roots from the same native request.
  Stream<ConnectedEngineResult> get refinements;
}

enum ConnectedEnginePurpose {
  manualHint(1),
  cpu(2),
  coaching(3);

  const ConnectedEnginePurpose(this.wireValue);
  final int wireValue;

  static ConnectedEnginePurpose? fromWire(int value) {
    for (final purpose in values) {
      if (purpose.wireValue == value) return purpose;
    }
    return null;
  }
}

enum ConnectedEnginePhase {
  classic(0),
  duckCompound(1),
  duckPlacement(2);

  const ConnectedEnginePhase(this.wireValue);
  final int wireValue;

  static ConnectedEnginePhase? fromWire(int value) {
    for (final phase in values) {
      if (phase.wireValue == value) return phase;
    }
    return null;
  }
}

typedef ConnectedEngineOpeningMove = ({int from, int to});

sealed class ConnectedEnginePacket {
  const ConnectedEnginePacket({required this.requestId});

  final int requestId;
}

/// An immutable copy of the board's policy; providers must not substitute their
/// own levels, limits, seed or opening history. Squares use a8=0 through h1=63.
final class ConnectedEngineRequest extends ConnectedEnginePacket {
  ConnectedEngineRequest({
    required super.requestId,
    this.wireVersion = 1,
    this.isPositionContext = false,
    required this.purpose,
    required this.phase,
    required this.fen,
    required this.selectedLevel,
    required this.effectiveLevel,
    required this.maxTime,
    required this.minCalcTime,
    required this.maxNodes,
    required this.maxDepth,
    required this.firstRootReserve,
    required this.seed,
    this.clock,
    List<ConnectedEngineOpeningMove> openingPrefix = const [],
    this.quickClassic = false,
    this.canonicalStart = false,
    this.duckOrigin,
  }) : openingPrefix = List.unmodifiable(openingPrefix);

  final ConnectedEnginePurpose purpose;
  final int wireVersion;

  /// A settled human position published under the standing subscription.
  final bool isPositionContext;
  bool get progressiveHint =>
      wireVersion == 2 && purpose != ConnectedEnginePurpose.cpu;
  final ConnectedEnginePhase phase;
  final String fen;

  /// Reversible halfmove clock; null is the wire's unknown value, 65535.
  final int? clock;
  final List<ConnectedEngineOpeningMove> openingPrefix;
  final int selectedLevel;
  final int effectiveLevel;
  final bool quickClassic;
  final bool canonicalStart;
  final int? duckOrigin;
  final Duration maxTime;
  ConnectedEngineRequest withTimeBudget(Duration budget) =>
      ConnectedEngineRequest(
        requestId: requestId,
        wireVersion: wireVersion,
        isPositionContext: isPositionContext,
        purpose: purpose,
        phase: phase,
        fen: fen,
        selectedLevel: selectedLevel,
        effectiveLevel: effectiveLevel,
        maxTime: budget,
        minCalcTime: minCalcTime,
        maxNodes: maxNodes,
        maxDepth: maxDepth,
        firstRootReserve: firstRootReserve,
        seed: seed,
        clock: clock,
        openingPrefix: openingPrefix,
        quickClassic: quickClassic,
        canonicalStart: canonicalStart,
        duckOrigin: duckOrigin,
      );

  final Duration minCalcTime;
  final int maxNodes;
  final int maxDepth;
  final int firstRootReserve;
  final int seed;
}

final class ConnectedEngineCancel extends ConnectedEnginePacket {
  const ConnectedEngineCancel({required super.requestId, this.wireVersion = 1});
  final int wireVersion;
}

/// Scored Classic CPU root for the exact selected move.
typedef ConnectedEngineCpuRoot = ({int completedDepth, bool fullRoot});

/// Raw wire coordinates: 255 means absent; promotion is 0 or ASCII q/r/b/n.
/// The board remains responsible for move legality and current-request checks.
final class ConnectedEngineResult {
  const ConnectedEngineResult({
    required this.from,
    required this.to,
    this.promotion = 0,
    this.duckDestination = 255,
    this.cpuRoot,
  });

  final int from;
  final int to;
  final int promotion;
  final int duckDestination;
  final ConnectedEngineCpuRoot? cpuRoot;

  bool sameMoveAs(ConnectedEngineResult? other) =>
      other != null &&
      from == other.from &&
      to == other.to &&
      promotion == other.promotion &&
      duckDestination == other.duckDestination;
}
