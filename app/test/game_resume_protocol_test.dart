import 'dart:typed_data';

import 'package:flutter_test/flutter_test.dart';
import 'package:litch_mobile/src/controllers/game_resume_controller.dart';
import 'package:litch_mobile/src/models/game_archive.dart';
import 'package:litch_mobile/src/models/game_resume_position.dart';
import 'package:litch_mobile/src/services/game_history_protocol.dart';
import 'package:litch_mobile/src/services/game_resume_protocol.dart';

import 'post_game_review_test_fixture.dart';

void main() {
  test('exact pinned v1 offsets and minimum-MTU fragmented round trip', () {
    final json = completedClassicArchive().toJson();
    json['boardGameId'] = '00112233445566778899aabbccddeeff';
    json['gameId'] = json['boardGameId'];
    final current = GameArchive.fromJson(json);
    final target = GameResumePosition.fromArchive(duckArchive(), 1);
    final bytes = GameResumeProtocol.prepare(
      target: target,
      current: current,
      requestId: 0x12345678,
    );
    final data = ByteData.sublistView(bytes);
    expect(bytes.length, 85);
    expect(bytes.sublist(0, 7), [1, 2, 0, 0x78, 0x56, 0x34, 0x12]);
    expect(data.getUint64(23, Endian.little), current.lineRevision);
    expect(data.getUint16(31, Endian.little), 1);
    expect(
      GameHistoryCodec.decodePosition(
        Uint8List.sublistView(bytes, 33, 76),
        ply: 0,
      ).duckSquare,
      27,
    );
    expect(bytes.sublist(76), everyElement(0));
    for (final maximum in [10, 20, 485]) {
      final fragments = GameResumeProtocol.fragments(bytes, maximum);
      final reconstructed = <int>[];
      for (var index = 0; index < fragments.length; index++) {
        final record = fragments[index];
        expect(record.length, lessThanOrEqualTo(maximum));
        expect(record[0], 1);
        expect(record[1] & 1, index == 0 ? 1 : 0);
        expect(record[1] & 2, index == fragments.length - 1 ? 2 : 0);
        reconstructed.addAll(record.sublist(index == 0 ? 4 : 2));
      }
      expect(reconstructed, bytes);
    }
  });

  test('identity is explicit only on commit and confirm return', () {
    expect(GameResumeProtocol.command(0, 0), [0, 0, 0, 0, 0, 0]);
    expect(GameResumeProtocol.command(0x12345678, 2), [
      0x78,
      0x56,
      0x34,
      0x12,
      2,
      1,
    ]);
    expect(GameResumeProtocol.command(1, 6), [1, 0, 0, 0, 6, 1]);
    expect(GameResumeProtocol.command(0x78563412, 7), [
      0x12,
      0x34,
      0x56,
      0x78,
      7,
      0,
    ]);
    expect(GameResumeProtocol.command(0x78563412, 7, confirmed: true), [
      0x12,
      0x34,
      0x56,
      0x78,
      7,
      1,
    ]);
    expect(
      () => GameResumeProtocol.command(1, 6, confirmed: true),
      throwsFormatException,
    );
    expect(() => GameResumeProtocol.command(0, 2), throwsFormatException);
  });

  test('automatic placement is a separate negotiated begin bit', () {
    expect(GameResumeProtocol.command(0, 0, automatic: true), [0, 0, 0, 0, 0, 1]);
    expect(GameResumeProtocol.command(42, 1, automatic: true), [42, 0, 0, 0, 1, 1]);
    expect(GameResumeProtocol.command(42, 1), [42, 0, 0, 0, 1, 0]);
    expect(
      () => GameResumeProtocol.command(42, 2, automatic: true),
      throwsFormatException,
    );

    final state = Uint8List.fromList([42, 0, 0, 0, 2, 0, 0, 0, 0, 0]);
    expect(GameResumeProtocol.decode(state)!.automaticPlacement, isFalse);
    expect(
      GameResumeProtocol.decode(state, supportsAutomaticPlacement: true)!
          .automaticPlacement,
      isTrue,
    );
    state[6] = 2;
    expect(
      GameResumeProtocol.decode(state, supportsAutomaticPlacement: true)!
          .automaticPlacement,
      isFalse,
      reason: 'A setup that needs the legacy identity check stays manual.',
    );
  });

  test(
    'Saving and Craft states are not start authority; malformed packets rejected',
    () {
      final state = Uint8List.fromList([42, 0, 0, 0, 6, 0, 4, 1, 0, 0]);
      expect(GameResumeProtocol.decode(state)!.phase, GameResumePhase.saving);
      state[4] = 5;
      state[6] = 16;
      expect(GameResumeProtocol.decode(state)!.suspended, true);
      state[6] = 128;
      expect(GameResumeProtocol.decode(state), isNull);
      expect(GameResumeProtocol.decode(Uint8List(9)), isNull);
    },
  );
}
