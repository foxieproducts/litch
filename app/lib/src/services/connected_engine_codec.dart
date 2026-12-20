import 'dart:typed_data';

import 'connected_engine_provider.dart';

/// Connected engine messages use Ordered for phone replies and ReverseObject
/// for board requests. Decoding does not authorize a search or establish
/// position legality: connection and board authority checks remain separate.
abstract final class ConnectedEngineCodec {
  static const int orderedOpcode = 30;
  static const int reverseObjectOpcode = 0x47;
  static const int capabilityStateCode = 48;
  static const int progressiveCapabilityStateCode = 50;
  static const int version = 1;
  static const int progressiveVersion = 2;
  static const int requestHeaderBytes = 31;
  static const int maximumFenBytes = 127;
  static const int maximumOpeningPlies = 16;
  static const int absentSquare = 255;
  static const int unknownClock = 65535;

  static ConnectedEnginePacket? tryDecode(Uint8List body) {
    if (body.length < 6 ||
        (body[0] != version && body[0] != progressiveVersion)) {
      return null;
    }
    final data = ByteData.sublistView(body);
    final requestId = data.getUint32(2, Endian.little);
    if (requestId == 0) return null;
    if (body[1] == 2) {
      return body.length == 6
          ? ConnectedEngineCancel(requestId: requestId, wireVersion: body[0])
          : null;
    }
    final isPositionContext = body[0] == progressiveVersion && body[1] == 3;
    if ((body[1] != 1 && !isPositionContext) ||
        body.length < requestHeaderBytes) {
      return null;
    }

    final purpose = ConnectedEnginePurpose.fromWire(body[6]);
    final phase = ConnectedEnginePhase.fromWire(body[7]);
    final selectedLevel = body[8];
    final effectiveLevel = body[9];
    final flags = body[10];
    final duckOrigin = body[11];
    final budgetMs = data.getUint16(12, Endian.little);
    final minCalcMs = data.getUint16(14, Endian.little);
    final maxDepth = body[20];
    final clock = data.getUint16(23, Endian.little);
    final prefixCount = body[29];
    final fenLength = body[30];
    if (purpose == null ||
        (isPositionContext && purpose == ConnectedEnginePurpose.cpu) ||
        phase == null ||
        selectedLevel < 1 ||
        selectedLevel > 11 ||
        effectiveLevel < 1 ||
        effectiveLevel > selectedLevel ||
        (flags & ~3) != 0 ||
        (!_isSquare(duckOrigin) && duckOrigin != absentSquare) ||
        budgetMs < 1 ||
        budgetMs > _maxBudgetMs(body[0], purpose) ||
        minCalcMs > budgetMs ||
        maxDepth > 31 ||
        prefixCount > maximumOpeningPlies ||
        fenLength < 1 ||
        fenLength > maximumFenBytes ||
        body.length != requestHeaderBytes + fenLength + 2 * prefixCount) {
      return null;
    }
    if (purpose != ConnectedEnginePurpose.cpu &&
        (selectedLevel != 11 || effectiveLevel != 11)) {
      return null;
    }
    final quickClassic = (flags & 1) != 0;
    final canonicalStart = (flags & 2) != 0;
    if (phase == ConnectedEnginePhase.classic) {
      if (duckOrigin != absentSquare) return null;
    } else if (quickClassic || canonicalStart || prefixCount != 0) {
      return null;
    }
    if (prefixCount != 0 && !canonicalStart) return null;

    final fenEnd = requestHeaderBytes + fenLength;
    final fenBytes = body.sublist(requestHeaderBytes, fenEnd);
    if (fenBytes.any((byte) => byte < 32 || byte > 126)) return null;
    final prefix = <ConnectedEngineOpeningMove>[];
    for (var offset = fenEnd; offset < body.length; offset += 2) {
      final from = body[offset];
      final to = body[offset + 1];
      if (!_isSquare(from) || !_isSquare(to) || from == to) return null;
      prefix.add((from: from, to: to));
    }
    return ConnectedEngineRequest(
      requestId: requestId,
      wireVersion: body[0],
      isPositionContext: isPositionContext,
      purpose: purpose,
      phase: phase,
      fen: String.fromCharCodes(fenBytes),
      selectedLevel: selectedLevel,
      effectiveLevel: effectiveLevel,
      quickClassic: quickClassic,
      canonicalStart: canonicalStart,
      duckOrigin: duckOrigin == absentSquare ? null : duckOrigin,
      maxTime: Duration(milliseconds: budgetMs),
      minCalcTime: Duration(milliseconds: minCalcMs),
      maxNodes: data.getUint32(16, Endian.little),
      maxDepth: maxDepth,
      firstRootReserve: data.getUint16(21, Endian.little),
      clock: clock == unknownClock ? null : clock,
      seed: data.getUint32(25, Endian.little),
      openingPrefix: prefix,
    );
  }

  static int _maxBudgetMs(int wireVersion, ConnectedEnginePurpose purpose) {
    if (wireVersion == version) return 600;
    return purpose == ConnectedEnginePurpose.cpu ? 250 : 5000;
  }

  static Uint8List encodeReady({bool progressive = false}) =>
      Uint8List.fromList([version, progressive ? 4 : 1]);

  static Uint8List encodeSubscribePositions() =>
      Uint8List.fromList([version, 8]);

  static Uint8List encodeDisable() => Uint8List.fromList([version, 0]);

  static Uint8List encodeDecline(int requestId) => _reply(3, requestId, 6);

  static Uint8List encodeResult(
    ConnectedEngineRequest request,
    ConnectedEngineResult result, {
    bool provisional = false,
  }) {
    if (!isValidResult(request, result) ||
        (provisional && !request.progressiveHint)) {
      throw const FormatException('Invalid connected engine result.');
    }
    final action = request.progressiveHint ? (provisional ? 5 : 6) : 2;
    final body = _reply(action, request.requestId, 10);
    body[6] = result.from;
    body[7] = result.to;
    body[8] = result.promotion;
    body[9] = result.duckDestination;
    final root = result.cpuRoot;
    if (request.wireVersion == progressiveVersion &&
        request.purpose == ConnectedEnginePurpose.cpu &&
        request.phase == ConnectedEnginePhase.classic &&
        root != null &&
        root.completedDepth > 0) {
      final depth = root.completedDepth.clamp(1, 15);
      body[1] = 7;
      body[6] |= (depth & 3) << 6;
      body[7] |= ((depth >> 2) & 3) << 6;
      if (root.fullRoot) body[8] |= 0x80;
    }
    return body;
  }

  static bool isValidResult(
    ConnectedEngineRequest request,
    ConnectedEngineResult result,
  ) {
    if (!_isRequestId(request.requestId)) return false;
    if (request.phase == ConnectedEnginePhase.duckPlacement) {
      return result.from == absentSquare &&
          result.to == absentSquare &&
          result.promotion == 0 &&
          _isSquare(result.duckDestination);
    }
    if (!_isSquare(result.from) ||
        !_isSquare(result.to) ||
        result.from == result.to ||
        !const [0, 113, 114, 98, 110].contains(result.promotion)) {
      return false;
    }
    return switch (request.phase) {
      ConnectedEnginePhase.classic => result.duckDestination == absentSquare,
      // Capturing a king finishes the turn without a Duck placement. The board
      // must establish that fact; the codec only accepts the absent sentinel.
      ConnectedEnginePhase.duckCompound =>
        result.duckDestination == absentSquare ||
            _isSquare(result.duckDestination),
      ConnectedEnginePhase.duckPlacement => false,
    };
  }

  static Uint8List _reply(int kind, int requestId, int length) {
    if (!_isRequestId(requestId)) {
      throw const FormatException('Invalid connected engine request ID.');
    }
    final body = Uint8List(length);
    body[0] = version;
    body[1] = kind;
    ByteData.sublistView(body).setUint32(2, requestId, Endian.little);
    return body;
  }

  static bool _isRequestId(int value) => value > 0 && value <= 0xffffffff;

  static bool _isSquare(int value) => value >= 0 && value < 64;
}
