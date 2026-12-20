import 'dart:convert';

import 'package:flutter_test/flutter_test.dart';
import 'package:litch_mobile/src/models/game_resume_position.dart';
import 'package:litch_mobile/src/services/game_history_protocol.dart';

import 'post_game_review_test_fixture.dart';

void main() {
  test(
    'physical resume preserves full uint32 counters without analysis limits',
    () {
      const fen = '4k3/8/8/8/8/8/8/4K3 w - - 4294967295 4294967295';
      final branch = GameResumePosition.fromFen(fen);
      expect(branch.position.fen, fen);
      final wire = GameHistoryCodec.encodePosition(
        branch.position,
        branch.variant,
      );
      expect(GameHistoryCodec.decodePosition(wire, ply: 0).fen, fen);
      expect(
        () => GameResumePosition.fromFen(
          fen.replaceAll('4294967295', '4294967296'),
        ),
        throwsFormatException,
      );
    },
  );
  test(
    'every available partial position branches without changing its source',
    () {
      final archive = partialClassicArchive();
      final before = jsonEncode(archive.toJson());
      for (var index = 0; index < archive.positions.length; index++) {
        final branch = GameResumePosition.fromArchive(archive, index);
        expect(branch.position.fen, archive.positions[index].fen);
        expect(branch.position.ply, 0);
        expect(branch.source!.sourcePly, archive.positions[index].ply);
        expect(branch.source!.sourceLibraryId, archive.libraryId);
        expect(
          GameHistoryCodec.encodePosition(branch.position, branch.variant),
          hasLength(43),
        );
      }
      expect(jsonEncode(archive.toJson()), before);
    },
  );

  test('Duck branch keeps independent Duck placement and complete turn', () {
    final archive = duckArchive();
    for (var index = 0; index < archive.positions.length; index++) {
      final branch = GameResumePosition.fromArchive(archive, index);
      expect(branch.position.duckSquare, archive.positions[index].duckSquare);
      expect(branch.snapshot.gameStatus!.duckMovePending, false);
      expect(
        branch.occupancy & (BigInt.one << branch.position.duckSquare!),
        isNot(BigInt.zero),
      );
    }
  });

  test('FEN keeps side, castling, en passant and move counters', () {
    final branch = GameResumePosition.fromFen('  $classicAfterE4  ');
    expect(branch.position.fen, classicAfterE4);
    expect(branch.source, isNull);
    final encoded = GameHistoryCodec.encodePosition(
      branch.position,
      branch.variant,
    );
    expect(
      GameHistoryCodec.decodePosition(encoded, ply: 0).fen,
      classicAfterE4,
    );
    expect(
      () => GameResumePosition.fromFen('8/8/8/8/8/8/8/8 w - - 0 1'),
      throwsFormatException,
    );
  });
}
