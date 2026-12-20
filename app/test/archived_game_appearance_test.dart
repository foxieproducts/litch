import 'dart:io';
import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:litch_mobile/src/models/game_archive.dart';
import 'package:litch_mobile/src/models/game_resume_position.dart';
import 'package:litch_mobile/src/models/litch_piece_color.dart';
import 'package:litch_mobile/src/models/post_game_review.dart';
import 'package:litch_mobile/src/services/game_library_repository.dart';
import 'package:litch_mobile/src/services/game_library_store.dart';
import 'package:litch_mobile/src/widgets/game_position_thumbnail.dart';
import 'package:litch_mobile/src/widgets/home_chessboard.dart';

const gameId = '2a000000000000000000000000000000';
const fen = 'rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1';
ArchivedGameAppearance appearance({int first = 2, int p1 = 185, int p2 = 76}) =>
    ArchivedGameAppearance(
      boardIdentity: 'enrolled-test-board',
      gameId: gameId,
      lineRevision: 1,
      settingsRevision: 17,
      observedAt: DateTime.utc(2026, 11, 29),
      firstPlayer: first,
      p1EndPieceWheel: p1,
      p2EndPieceWheel: p2,
    );
GameArchive archive([ArchivedGameAppearance? colors]) => GameArchive(
  libraryId: 'palette-game',
  boardGameId: gameId,
  createdAt: DateTime.utc(2026, 11, 29),
  updatedAt: DateTime.utc(2026, 11, 29),
  status: GameArchiveStatus.active,
  captureQuality: GameCaptureQuality.complete,
  variant: GameVariant.classic,
  outcome: GameOutcome.ongoing,
  winner: GameWinner.none,
  lineRevision: 1,
  positions: const [ArchivedPosition(ply: 0, fen: fen)],
  transitions: const [],
  whitePlayer: const ArchivedPlayerAttribution.guest(),
  blackPlayer: const ArchivedPlayerAttribution.computer(),
  appearance: colors,
);

void main() {
  test(
    'physical end colors follow firstPlayer, not CPU or chess-piece case guesses',
    () {
      for (final first in [1, 2]) {
        for (final wheels in [(185, 76), (151, 76), (76, 185), (17, 137)]) {
          final stored = archive(
            appearance(first: first, p1: wheels.$1, p2: wheels.$2),
          );
          final roundtrip = GameArchive.fromJson(stored.toJson());
          final board = PostGameReviewTimeline(roundtrip).boardSnapshotAt(0);
          expect(board.physicalStatus!.p1AtOppositeEnd, first == 2);
          expect(
            litchPieceAccentColor(board, whitePiece: true),
            litchWheelPreviewColor(first == 1 ? wheels.$1 : wheels.$2),
          );
          expect(
            litchPieceAccentColor(board, whitePiece: false),
            litchWheelPreviewColor(first == 1 ? wheels.$2 : wheels.$1),
          );
          expect(roundtrip.blackPlayer.kind, ArchivedPlayerKind.computer);
          expect(roundtrip.appearance!.toJson(), stored.appearance!.toJson());
        }
      }
    },
  );

  test(
    'old records stay unknown; rename, player edits, branch and resume preserve known theme',
    () {
      final oldJson = archive().toJson()..['schemaVersion'] = 5;
      final old = GameArchive.fromJson(oldJson);
      expect(old.appearance, isNull);
      expect(
        PostGameReviewTimeline(old).boardSnapshotAt(0).playerColorsConfirmed,
        isFalse,
      );
      final original = archive(appearance());
      final changed = original.assignPlayers(
        whitePlayer: const ArchivedPlayerAttribution.unknown(),
        blackPlayer: const ArchivedPlayerAttribution.computer(),
      );
      expect(changed.appearance, same(original.appearance));
      final branch = original.branchAt(
        ply: 0,
        libraryId: 'new-app-branch',
        gameId: 'app-branch',
        createdAt: DateTime.utc(2026, 11, 30),
        whitePlayer: original.whitePlayer,
        blackPlayer: original.blackPlayer,
      );
      expect(branch.appearance, same(original.appearance));
      final preview = GameResumePosition.fromArchive(original, 0).snapshot;
      expect(preview.p1PieceWheel, 185);
      expect(preview.p2PieceWheel, 76);
      expect(preview.physicalStatus!.p1AtOppositeEnd, isTrue);
      expect(
        GameResumePosition.fromFen(fen).snapshot.playerColorsConfirmed,
        isFalse,
      );
    },
  );

  test(
    'invalid appearance fails validation without normalizing or inventing colors',
    () {
      expect(() => archive(appearance(p1: 256)), throwsFormatException);
      expect(() => archive(appearance(first: 3)), throwsFormatException);
      final json = appearance().toJson()..['source'] = 'historicalBoardProof';
      expect(
        () => ArchivedGameAppearance.fromJson(json),
        throwsFormatException,
      );
    },
  );

  test(
    'offline library retains first observed theme and never replaces profiles',
    () async {
      final dir = await Directory.systemTemp.createTemp(
        'litch-archive-palette-',
      );
      try {
        final repo = GameLibraryRepository(GameLibraryStore(dir));
        final game = archive();
        await repo.save(game);
        await repo.captureCurrentBoardAppearance(
          expected: game,
          appearance: appearance(),
          isCurrent: () => true,
        );
        await repo.captureCurrentBoardAppearance(
          expected: game,
          appearance: appearance(p1: 10, p2: 160),
          isCurrent: () => true,
        );
        await repo.close();
        final offline = GameLibraryRepository(GameLibraryStore(dir));
        final saved = await offline.findByBoardGameId(gameId);
        expect(saved!.appearance!.p1EndPieceWheel, 185);
        expect(saved.appearance!.p2EndPieceWheel, 76);
        expect(saved.blackPlayer.kind, ArchivedPlayerKind.computer);
        expect(saved.whitePlayer.kind, ArchivedPlayerKind.guest);
        expect(saved.positions.last.fen, fen);
        await offline.close();
      } finally {
        await dir.delete(recursive: true);
      }
    },
  );

  test('retired owner cannot add appearance to a saved game', () async {
    final dir = await Directory.systemTemp.createTemp(
      'litch-archive-palette-fence-',
    );
    try {
      final repo = GameLibraryRepository(GameLibraryStore(dir));
      final game = archive();
      await repo.save(game);
      expect(
        await repo.captureCurrentBoardAppearance(
          expected: game,
          appearance: appearance(),
          isCurrent: () => false,
        ),
        isNull,
      );
      expect((await repo.findByBoardGameId(gameId))!.appearance, isNull);
      await repo.close();
    } finally {
      await dir.delete(recursive: true);
    }
  });

  test(
    'different game or newer current revision cannot receive stale appearance',
    () async {
      final dir = await Directory.systemTemp.createTemp(
        'litch-archive-palette-stale-',
      );
      try {
        final repo = GameLibraryRepository(GameLibraryStore(dir));
        final game = archive();
        final newer = GameArchive.fromJson({
          ...game.toJson(),
          'lineRevision': 2,
        });
        await repo.save(newer);
        expect(
          await repo.captureCurrentBoardAppearance(
            expected: game,
            appearance: appearance(),
            isCurrent: () => true,
          ),
          isNull,
        );
        expect((await repo.findByBoardGameId(gameId))!.appearance, isNull);
        final other = ArchivedGameAppearance.fromJson({
          ...appearance().toJson(),
          'gameId': 'different-game',
          'lineRevision': 2,
        });
        expect(
          await repo.captureCurrentBoardAppearance(
            expected: newer,
            appearance: other,
            isCurrent: () => true,
          ),
          isNull,
        );
        expect((await repo.findByBoardGameId(gameId))!.appearance, isNull);
        await repo.close();
      } finally {
        await dir.delete(recursive: true);
      }
    },
  );

  test(
    'session retirement during appearance write restores untouched archive',
    () async {
      final dir = await Directory.systemTemp.createTemp(
        'litch-archive-palette-write-',
      );
      try {
        var current = true;
        final store = _RetiringStore(dir, () => current = false);
        final repo = GameLibraryRepository(store);
        final game = archive();
        await repo.save(game);
        expect(
          await repo.captureCurrentBoardAppearance(
            expected: game,
            appearance: appearance(),
            isCurrent: () => current,
          ),
          isNull,
        );
        final saved = (await repo.findByBoardGameId(gameId))!;
        expect(saved.toJson(), game.toJson());
        await repo.close();
      } finally {
        await dir.delete(recursive: true);
      }
    },
  );

  testWidgets(
    'Games thumbnail paints archived logical green/purple and preserves neutral legacy',
    (tester) async {
      await tester.pumpWidget(
        MaterialApp(
          home: GamePositionThumbnail(archive: archive(appearance())),
        ),
      );
      final dynamic painter = tester
          .widget<CustomPaint>(
            find.byKey(const ValueKey('game-thumbnail-palette-game')),
          )
          .painter;
      expect(painter.whiteColor, litchWheelPreviewColor(76));
      expect(painter.blackColor, litchWheelPreviewColor(185));
      await tester.pumpWidget(
        MaterialApp(home: GamePositionThumbnail(archive: archive())),
      );
      final dynamic unknown = tester
          .widget<CustomPaint>(
            find.byKey(const ValueKey('game-thumbnail-palette-game')),
          )
          .painter;
      expect(unknown.whiteColor, const Color(0xFFF7F1E4));
      expect(unknown.blackColor, const Color(0xFF203342));
    },
  );
}

class _RetiringStore extends GameLibraryStore {
  const _RetiringStore(super.directory, this.retire);
  final void Function() retire;
  @override
  Future<void> save(GameArchive game) async {
    await super.save(game);
    if (game.appearance != null) retire();
  }
}
