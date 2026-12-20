import 'home_board_snapshot.dart';
import 'litch_end_palette.dart';

/// A verified observation while this game was the connected board's current
/// line. It is not a claim that these colors were used for every earlier move.
/// The first observation is retained, including after settings changes.
class ArchivedGameAppearance {
  const ArchivedGameAppearance({
    required this.boardIdentity,
    required this.gameId,
    required this.lineRevision,
    required this.settingsRevision,
    required this.observedAt,
    required this.firstPlayer,
    required this.p1EndPieceWheel,
    required this.p2EndPieceWheel,
  });

  final String boardIdentity;
  final String gameId;
  final int lineRevision;
  final int settingsRevision;
  final DateTime observedAt;
  final int firstPlayer;
  final int p1EndPieceWheel;
  final int p2EndPieceWheel;

  int wheelForSide(HomeSide side) =>
      LitchEndPalette.usesP2End(
        whitePiece: side == HomeSide.white,
        whiteAtP2: firstPlayer == 2,
      )
      ? p2EndPieceWheel
      : p1EndPieceWheel;

  void validate() {
    if (boardIdentity.isEmpty ||
        boardIdentity.length > 256 ||
        gameId.isEmpty ||
        gameId.length > 128 ||
        lineRevision < 0 ||
        lineRevision > 0x7fffffffffffffff ||
        settingsRevision <= 0 ||
        settingsRevision >= 0xffffffff ||
        (firstPlayer != 1 && firstPlayer != 2) ||
        p1EndPieceWheel < 0 ||
        p1EndPieceWheel > 255 ||
        p2EndPieceWheel < 0 ||
        p2EndPieceWheel > 255) {
      throw const FormatException('Invalid archived board appearance.');
    }
  }

  Map<String, Object?> toJson() => {
    'source': 'observedCurrentBoard',
    'boardIdentity': boardIdentity,
    'gameId': gameId,
    'lineRevision': lineRevision,
    'settingsRevision': settingsRevision,
    'observedAt': observedAt.toUtc().toIso8601String(),
    'firstPlayer': firstPlayer,
    'p1EndPieceWheel': p1EndPieceWheel,
    'p2EndPieceWheel': p2EndPieceWheel,
  };

  factory ArchivedGameAppearance.fromJson(Map<String, Object?> json) {
    if (json['source'] != 'observedCurrentBoard' ||
        json['boardIdentity'] is! String ||
        json['gameId'] is! String ||
        json['observedAt'] is! String ||
        json['lineRevision'] is! int ||
        json['settingsRevision'] is! int ||
        json['firstPlayer'] is! int ||
        json['p1EndPieceWheel'] is! int ||
        json['p2EndPieceWheel'] is! int) {
      throw const FormatException('Invalid archived appearance provenance.');
    }
    final result = ArchivedGameAppearance(
      boardIdentity: json['boardIdentity']! as String,
      gameId: json['gameId']! as String,
      lineRevision: json['lineRevision']! as int,
      settingsRevision: json['settingsRevision']! as int,
      observedAt: DateTime.parse(json['observedAt']! as String).toUtc(),
      firstPlayer: json['firstPlayer']! as int,
      p1EndPieceWheel: json['p1EndPieceWheel']! as int,
      p2EndPieceWheel: json['p2EndPieceWheel']! as int,
    );
    result.validate();
    return result;
  }
}

HomeBoardSnapshot withArchivedAppearance(
  HomeBoardSnapshot position,
  ArchivedGameAppearance? appearance,
) => appearance == null
    ? position.copyWith(playerColorsConfirmed: false)
    : position.copyWith(
        p1PieceWheel: appearance.p1EndPieceWheel,
        p2PieceWheel: appearance.p2EndPieceWheel,
        playerColorsConfirmed: true,
        physicalStatus: HomePhysicalBoardStatus(
          // Review has its own orientation control; this preserves end/tint
          // ownership without borrowing the currently connected board's pose.
          rotated: false,
          p1AtOppositeEnd: appearance.firstPlayer == 2,
        ),
      );
