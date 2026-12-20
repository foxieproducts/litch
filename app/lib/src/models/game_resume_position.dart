import 'package:chess/chess.dart' as rules;

import 'game_archive.dart';
import 'home_board_snapshot.dart';
import 'standard_chess_replay.dart';

/// A new board game's starting position, never a mutation of its source archive.
/// Saved Duck positions are complete compound turns; their Duck square is
/// separate from the six-field FEN. Missing earlier history is not invented.
class GameResumePosition {
  const GameResumePosition._({
    required this.position,
    required this.variant,
    this.source,
    this.sourceArchive,
  });

  factory GameResumePosition.fromFen(String input) {
    final fen = validatedStandardChessInitialPosition(
      input.trim(),
      maximumInitialCounter: 0xffffffff,
    ).fen;
    return GameResumePosition._(
      position: ArchivedPosition(ply: 0, fen: fen),
      variant: GameVariant.classic,
    );
  }

  factory GameResumePosition.fromArchive(GameArchive archive, int index) {
    archive.validate();
    RangeError.checkValidIndex(index, archive.positions, 'index');
    final selected = archive.positions[index];
    if (archive.variant == GameVariant.classic) {
      validatedStandardChessInitialPosition(
        selected.fen,
        maximumInitialCounter: 0xffffffff,
      );
    }
    return GameResumePosition._(
      position: ArchivedPosition(
        ply: 0,
        fen: selected.fen,
        duckSquare: selected.duckSquare,
      ),
      variant: archive.variant,
      sourceArchive: archive,
      source: BranchProvenance(
        sourceLibraryId: archive.libraryId,
        sourcePly: selected.ply,
      ),
    );
  }

  final ArchivedPosition position;
  final GameVariant variant;
  final BranchProvenance? source;
  final GameArchive? sourceArchive;

  bool sameStartingPoint(GameResumePosition other) =>
      variant == other.variant &&
      position.fen == other.position.fen &&
      position.duckSquare == other.position.duckSquare &&
      source?.sourceLibraryId == other.source?.sourceLibraryId &&
      source?.sourcePly == other.source?.sourcePly;

  /// Only results proved by this position. A prior resignation, timeout or
  /// repetition in the source history does not make a new root terminal.
  GameOutcome? get terminalOutcome {
    if (variant == GameVariant.duck) {
      final pieces = chess.pieces.values;
      return !pieces.contains('K') || !pieces.contains('k')
          ? GameOutcome.kingCaptured
          : null;
    }
    final root = rules.Chess.fromFEN(position.fen);
    if (root.in_checkmate) return GameOutcome.checkmate;
    if (root.in_draw) return GameOutcome.draw;
    return null;
  }

  HomeChessPosition get chess => HomeChessPosition.tryParse(position.fen)!;

  BigInt get occupancy =>
      chess.occupiedSquares |
      (position.duckSquare == null
          ? BigInt.zero
          : BigInt.one << position.duckSquare!);

  HomeBoardSnapshot get snapshot => withArchivedAppearance(
    HomeBoardSnapshot(
      position: chess,
      gameStatus: HomeGameStatus(
        variant: variant.name,
        duckSquare: position.duckSquare,
        duckMovePending: false,
        outcome: 'ongoing',
        winner: 'none',
      ),
    ),
    sourceArchive?.appearance,
  );
}
