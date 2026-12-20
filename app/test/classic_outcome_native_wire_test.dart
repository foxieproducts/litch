import 'dart:io';
import 'dart:typed_data';

import 'package:flutter_test/flutter_test.dart';
import 'package:litch_mobile/src/models/home_board_snapshot.dart';
import 'package:litch_mobile/src/models/home_state_wire_codec.dart';

void main() {
  final runner =
      Platform.environment['LITCH_NATIVE_TEST_RUNNER'] ??
      Platform.environment['LITCHCRAFT_NATIVE_RUNNER'];
  test(
    'actual immediate and restored no-mate outcomes decode as Classic draws',
    () async {
      final temporary = await Directory.systemTemp.createTemp(
        'litch-classic-outcome-wire-',
      );
      try {
        await Directory('${temporary.path}/build').create();
        final result = await Process.run(
          File(runner!).absolute.path,
          const <String>[],
          workingDirectory: temporary.path,
          environment: const {
            'LITCH_NATIVE_TEST_FILTER': 'test_classic_outcome_adjudication',
          },
        );
        expect(
          result.exitCode,
          0,
          reason: '${result.stdout}\n${result.stderr}',
        );
        final pattern = RegExp(
          r'^\[CLASSIC_OUTCOME_HOME\] case=(\S+) cause=(timeout|resignation) '
          r'stage=(immediate|restored) hex=([0-9a-f]{200})$',
          multiLine: true,
        );
        final positions = <String, String>{};
        var sequence = 0;
        for (final match in pattern.allMatches(result.stdout as String)) {
          final hex = match[4]!;
          final bytes = Uint8List.fromList([
            for (var offset = 0; offset < hex.length; offset += 2)
              int.parse(hex.substring(offset, offset + 2), radix: 16),
          ]);
          expect(bytes.sublist(3, 6), [0, 0, 0]);
          expect(bytes[71], 3);
          final home = HomeStateWireCodec.tryDecode(
            bytes,
            sequence: ++sequence,
          );
          expect(home, isNotNull, reason: match[0]);
          expect(home!.action, HomeStateAction.idle);
          expect(home.gameStatus.variant, 'classic');
          expect(home.gameStatus.outcome, 'draw');
          expect(home.gameStatus.winner, 'none');
          expect(home.gameStatus.isFinished, isTrue);
          expect(home.clockStatus?.running, isFalse);
          expect(home.physicalMovePrompt, isNull);
          expect(
            home.position.pieces.values.any(
              (piece) => piece.toLowerCase() == 'q',
            ),
            isTrue,
            reason:
                'Only the prospective winner cannot mate; the other side has a queen.',
          );
          final key = '${match[1]}/${match[2]}/${match[3]}';
          expect(positions.containsKey(key), isFalse);
          positions[key] = home.position.fen;
        }
        for (final name in [
          'white_queen_bare_black',
          'black_queen_bare_white',
        ]) {
          for (final cause in ['timeout', 'resignation']) {
            final immediate = positions['$name/$cause/immediate'];
            expect(immediate, isNotNull);
            expect(positions['$name/$cause/restored'], immediate);
          }
        }
        expect(positions, hasLength(8));
      } finally {
        await temporary.delete(recursive: true);
      }
    },
    skip: runner == null
        ? 'Set LITCH_NATIVE_TEST_RUNNER or LITCHCRAFT_NATIVE_RUNNER to the native aggregate test executable'
        : false,
  );
}
