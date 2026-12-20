import 'dart:typed_data';

import '../services/connected_engine_provider.dart';
import '../services/game_history_protocol.dart';
import 'home_board_snapshot.dart';

/// A move the board has actually selected for play or displayed as assistance.
/// The Ordered response to a phone submission acknowledges an earlier step.
final class PhoneMoveReceipt {
  const PhoneMoveReceipt._({
    required this.purpose,
    required this.elapsedMs,
    required this.rootChecksum,
    required this.side,
    required this.isDuck,
    required this.placementOnly,
    required this.from,
    required this.to,
    required this.promotion,
    required this.duckDestination,
  });

  static const stateCode = 49;
  final ConnectedEnginePurpose purpose;
  final int elapsedMs;
  final int rootChecksum;
  final HomeSide side;
  final bool isDuck;
  final bool placementOnly;
  final int from;
  final int to;
  final String promotion;
  final int? duckDestination;

  static bool isClear(Uint8List body) =>
      body.length == 10 &&
      body.first == 0x10 &&
      body.skip(1).every((byte) => byte == 0);

  static PhoneMoveReceipt? decode(Uint8List body) {
    if (body.length != 10 || body[0] >> 4 != 1) return null;
    final purpose = ConnectedEnginePurpose.fromWire(body[0] & 3);
    if (purpose == null) return null;
    final data = ByteData.sublistView(body);
    final move = data.getUint16(7, Endian.little) | (body[9] << 16);
    final from = move & 63;
    final to = (move >> 6) & 63;
    final promotionCode = (move >> 12) & 7;
    final duck = (move >> 15) & 127;
    final isDuck = (body[0] & 4) != 0;
    final placementOnly = (move & (1 << 22)) != 0;
    if (move >> 23 != 0 ||
        from == to ||
        promotionCode > 4 ||
        duck > 64 ||
        (placementOnly &&
            (!isDuck || duck == 64 || purpose == ConnectedEnginePurpose.cpu)) ||
        (!isDuck && duck != 64)) {
      return null;
    }
    return PhoneMoveReceipt._(
      purpose: purpose,
      elapsedMs: data.getUint16(1, Endian.little),
      rootChecksum: data.getUint32(3, Endian.little),
      side: (body[0] & 8) == 0 ? HomeSide.white : HomeSide.black,
      isDuck: isDuck,
      placementOnly: placementOnly,
      from: from,
      to: to,
      promotion: const ['', 'Q', 'R', 'B', 'N'][promotionCode],
      duckDestination: duck == 64 ? null : duck,
    );
  }

  bool _matchesRequestRoot(String homeFen, int duckOrigin) {
    bool matches(String fen) =>
        GameHistoryCrc32.compute([...fen.codeUnits, duckOrigin]) ==
        rootChecksum;
    if (matches(homeFen)) return true;
    if (placementOnly) return false;

    // State 49 hashes the exact request, whose retained engine may export
    // counters as "0 1" while Home projects the authoritative game counters.
    // Support only that documented projection; preserve all position fields.
    final fields = homeFen.split(' ');
    if (fields.length != 6) return false;
    final engineFen = '${fields.take(4).join(' ')} 0 1';
    return engineFen != homeFen && matches(engineFen);
  }

  bool appliesTo(HomeBoardSnapshot board) {
    final position = board.position;
    final game = board.gameStatus;
    if (position == null ||
        game == null ||
        game.isFinished ||
        board.physicalStatus?.placementMode == true ||
        board.watchdogRestart ||
        isDuck != (game.variant.toLowerCase() == 'duck')) {
      return false;
    }

    final atRoot =
        position.sideToMove == side &&
        _matchesRequestRoot(position.fen, game.duckSquare ?? 255);
    if (purpose != ConnectedEnginePurpose.cpu) {
      final hint = board.visibleAssistance;
      if (!atRoot ||
          hint == null ||
          !hint.isReady ||
          !(hint.requested || hint.coachingOwned)) {
        return false;
      }
      if (placementOnly || (isDuck && game.duckMovePending)) {
        // Home retains the previous complete turn until the player places
        // the Duck. Its last move identifies the staged chess half of the turn.
        final plan = board.visibleDuckRelocation;
        final last = board.lastMoves;
        final staged = side == HomeSide.white ? last?.white : last?.black;
        final promoted = board.promotionConfirmation;
        return plan?.owner == HomeDuckRelocationOwner.human &&
            plan?.fromSquare == game.duckSquare &&
            last?.mostRecent == side &&
            staged?.fromSquare == from &&
            staged?.toSquare == to &&
            (promoted?.piece.toUpperCase() ?? '') == promotion &&
            (promoted == null ||
                (promoted.from == from && promoted.to == to)) &&
            duckDestination != null &&
            hint.move == null &&
            hint.duckMove == (from: game.duckSquare, to: duckDestination);
      }
      // Home can deliberately show only the chess step of a compound Duck hint.
      final duckStep = board.assistance?.duckMove;
      return hint.move == (from: from, to: to) &&
          (duckStep == null || duckStep.to == duckDestination);
    }
    if (atRoot) {
      final prompt = board.physicalMovePrompt;
      return (board.homeStateAction == HomeStateAction.cpu ||
              board.homeStateAction == HomeStateAction.lift ||
              board.homeStateAction == HomeStateAction.settle) &&
          prompt?.fromSquare == from &&
          prompt?.toSquare == to;
    }
    // Keep the source readable after the player has finished the CPU's move.
    final last = board.lastMoves;
    final move = side == HomeSide.white ? last?.white : last?.black;
    return position.sideToMove != side &&
        last?.mostRecent == side &&
        move?.fromSquare == from &&
        move?.toSquare == to &&
        (promotion.isEmpty ||
            position.pieces[to]?.toUpperCase() == promotion) &&
        (!isDuck || duckDestination == game.duckSquare || game.duckMovePending);
  }
}
