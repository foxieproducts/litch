import 'dart:typed_data';

import 'package:flutter_test/flutter_test.dart';
import 'package:litch_mobile/src/services/connected_engine_codec.dart';
import 'package:litch_mobile/src/services/connected_engine_provider.dart';

const _fen = 'rnbqkbnr/pppp1ppp/8/4p3/4P3/8/PPPP1PPP/RNBQKBNR w KQkq e6 0 2';

Uint8List _request({
  int purpose = 1,
  int phase = 0,
  int flags = 3,
  int origin = 255,
  String fen = _fen,
  List<int> prefix = const [52, 36, 12, 28],
}) => Uint8List.fromList([
  1, 1, // Version, request kind.
  0x12, 0x34, 0x56, 0x78, // ID 0x78563412, little endian.
  purpose, phase, 11, 11, flags, origin,
  0x58, 0x02, // 600 ms budget.
  0xf4, 0x01, // 500 ms minimum calculation.
  0x78, 0x56, 0x34, 0x12, // Node cap 0x12345678.
  31,
  2, 1, // First-root reserve 258.
  10, 0, // Known reversible halfmove clock.
  0x11, 0x22, 0x33, 0x44, // Seed 0x44332211.
  prefix.length ~/ 2, fen.length,
  ...fen.codeUnits,
  ...prefix,
]);

Uint8List _changed(Map<int, int> changes) {
  final body = _request();
  for (final entry in changes.entries) {
    body[entry.key] = entry.value;
  }
  return body;
}

ConnectedEngineRequest _decoded({int phase = 0}) =>
    ConnectedEngineCodec.tryDecode(
          phase == 0
              ? _request()
              : _request(phase: phase, flags: 0, origin: 27, prefix: []),
        )!
        as ConnectedEngineRequest;

void main() {
  test(
    'standing contexts carry the v2 human search policy and reply format',
    () {
      expect(ConnectedEngineCodec.encodeSubscribePositions(), [1, 8]);
      for (final phase in [0, 1, 2]) {
        for (final purpose in [1, 3]) {
          final bytes = _request(
            purpose: purpose,
            phase: phase,
            flags: 0,
            origin: phase == 0 ? 255 : 31,
            prefix: [],
          )..setAll(0, [2, 3]);
          final context =
              ConnectedEngineCodec.tryDecode(bytes)! as ConnectedEngineRequest;
          expect(context.isPositionContext, isTrue);
          expect(
            context
                .withTimeBudget(const Duration(milliseconds: 300))
                .isPositionContext,
            isTrue,
          );
          expect(context.fen, _fen);
          expect(context.purpose.wireValue, purpose);
          expect(context.phase.wireValue, phase);
          final move = phase == 2
              ? const ConnectedEngineResult(
                  from: 255,
                  to: 255,
                  duckDestination: 19,
                )
              : ConnectedEngineResult(
                  from: 52,
                  to: 36,
                  duckDestination: phase == 0 ? 255 : 19,
                );
          expect(
            ConnectedEngineCodec.encodeResult(
              context,
              move,
              provisional: true,
            )[1],
            5,
          );
          expect(ConnectedEngineCodec.encodeResult(context, move)[1], 6);
        }
      }
      expect(ConnectedEngineCodec.tryDecode(_changed({1: 3})), isNull);
      expect(
        ConnectedEngineCodec.tryDecode(
          _changed({0: 2, 1: 3, 6: 2, 12: 250, 13: 0, 14: 0, 15: 0}),
        ),
        isNull,
      );
      expect(_decoded().isPositionContext, isFalse);
    },
  );

  test('decodes every board policy field without substituting limits', () {
    final body = _request();
    final request =
        ConnectedEngineCodec.tryDecode(body)! as ConnectedEngineRequest;
    expect(ConnectedEngineCodec.orderedOpcode, 30);
    expect(ConnectedEngineCodec.reverseObjectOpcode, 0x47);
    expect(request.requestId, 0x78563412);
    expect(request.purpose, ConnectedEnginePurpose.manualHint);
    expect(request.phase, ConnectedEnginePhase.classic);
    expect(request.fen, _fen);
    expect(request.selectedLevel, 11);
    expect(request.effectiveLevel, 11);
    expect(request.quickClassic, isTrue);
    expect(request.canonicalStart, isTrue);
    expect(request.duckOrigin, isNull);
    expect(request.maxTime, const Duration(milliseconds: 600));
    expect(request.minCalcTime, const Duration(milliseconds: 500));
    expect(request.maxNodes, 0x12345678);
    expect(request.maxDepth, 31);
    expect(request.firstRootReserve, 258);
    expect(request.clock, 10);
    expect(request.seed, 0x44332211);
    expect(request.openingPrefix, [(from: 52, to: 36), (from: 12, to: 28)]);
    body.fillRange(0, body.length, 0);
    expect(request.fen, _fen);
    expect(request.openingPrefix.first, (from: 52, to: 36));
    expect(() => request.openingPrefix.clear(), throwsUnsupportedError);
  });

  test('v2 Classic CPU preserves the board Level 11 work ceilings', () {
    final body = _request(purpose: ConnectedEnginePurpose.cpu.wireValue)
      ..[0] = ConnectedEngineCodec.progressiveVersion;
    final data = ByteData.sublistView(body);
    data
      ..setUint16(12, 250, Endian.little)
      ..setUint16(14, 0, Endian.little)
      ..setUint32(16, 67759, Endian.little)
      ..setUint8(20, 16);
    final request =
        ConnectedEngineCodec.tryDecode(body)! as ConnectedEngineRequest;
    expect(request.purpose, ConnectedEnginePurpose.cpu);
    expect(request.phase, ConnectedEnginePhase.classic);
    expect(request.selectedLevel, 11);
    expect(request.effectiveLevel, 11);
    expect(request.maxTime, const Duration(milliseconds: 250));
    expect(request.maxNodes, 67759);
    expect(request.maxDepth, 16);
    expect(request.openingPrefix, [(from: 52, to: 36), (from: 12, to: 28)]);
  });

  test('retains unknown clock and unsigned policy boundaries', () {
    final body = _changed({
      2: 255,
      3: 255,
      4: 255,
      5: 255,
      12: 1,
      13: 0,
      14: 0,
      15: 0,
      16: 255,
      17: 255,
      18: 255,
      19: 255,
      20: 0,
      21: 255,
      22: 255,
      23: 255,
      24: 255,
      25: 255,
      26: 255,
      27: 255,
      28: 255,
    });
    final request =
        ConnectedEngineCodec.tryDecode(body)! as ConnectedEngineRequest;
    expect(request.requestId, 0xffffffff);
    expect(request.clock, isNull);
    expect(request.maxTime, const Duration(milliseconds: 1));
    expect(request.minCalcTime, Duration.zero);
    expect(request.maxNodes, 0xffffffff);
    expect(request.maxDepth, 0);
    expect(request.firstRootReserve, 65535);
    expect(request.seed, 0xffffffff);
  });

  test('accepts both Duck phases and preserves their origin', () {
    for (final phase in [1, 2]) {
      for (final origin in [0, 63, 255]) {
        final request =
            ConnectedEngineCodec.tryDecode(
                  _request(phase: phase, flags: 0, origin: origin, prefix: []),
                )!
                as ConnectedEngineRequest;
        expect(request.phase.wireValue, phase);
        expect(request.duckOrigin, origin == 255 ? null : origin);
        expect(request.openingPrefix, isEmpty);
      }
    }
  });

  test('validates selected and effective levels for each purpose', () {
    for (final purpose in [1, 2, 3]) {
      expect(
        ConnectedEngineCodec.tryDecode(_request(purpose: purpose)),
        isNotNull,
      );
    }
    final cpu = _changed({6: 2, 8: 8, 9: 1});
    expect(ConnectedEngineCodec.tryDecode(cpu), isA<ConnectedEngineRequest>());
    for (final changes in [
      {6: 2, 8: 0},
      {6: 2, 8: 12},
      {6: 2, 9: 0},
      {6: 2, 8: 8, 9: 9},
      {6: 1, 8: 10, 9: 10},
      {6: 3, 9: 10},
    ]) {
      expect(ConnectedEngineCodec.tryDecode(_changed(changes)), isNull);
    }
  });

  test('rejects truncated, extended and malformed request headers', () {
    final valid = _request();
    for (var length = 0; length < valid.length; ++length) {
      expect(ConnectedEngineCodec.tryDecode(valid.sublist(0, length)), isNull);
    }
    expect(
      ConnectedEngineCodec.tryDecode(Uint8List.fromList([...valid, 0])),
      isNull,
    );
    for (final changes in <Map<int, int>>[
      {0: 3},
      {1: 0},
      {1: 3},
      {2: 0, 3: 0, 4: 0, 5: 0},
      {6: 0},
      {6: 4},
      {7: 3},
      {10: 4},
      {11: 64},
      {11: 0},
      {12: 0, 13: 0},
      {12: 0x59, 13: 2},
      {14: 0x59, 15: 2},
      {20: 32},
      {29: 17},
      {30: 0},
      {30: 128},
    ]) {
      expect(
        ConnectedEngineCodec.tryDecode(_changed(changes)),
        isNull,
        reason: 'malformed header bytes $changes',
      );
    }
  });

  test('bounds printable FEN and opening metadata without parsing chess', () {
    expect(
      ConnectedEngineCodec.tryDecode(_request(fen: 'D' * 127)),
      isNotNull,
      reason: 'Duck notation is not parsed as Classic chess by the wire codec.',
    );
    for (final fen in [
      '',
      'D' * 128,
      '8/8\n w - - 0 1',
      '\u0000',
      '\u007f',
      '\u0080',
    ]) {
      expect(ConnectedEngineCodec.tryDecode(_request(fen: fen)), isNull);
    }
    expect(
      ConnectedEngineCodec.tryDecode(
        _request(
          prefix: [
            for (var i = 0; i < 16; ++i) ...[0, 63],
          ],
        ),
      ),
      isNotNull,
    );
    for (final prefix in [
      [64, 0],
      [0, 255],
      [12, 12],
      [
        for (var i = 0; i < 17; ++i) ...[0, 63],
      ],
    ]) {
      expect(ConnectedEngineCodec.tryDecode(_request(prefix: prefix)), isNull);
    }
    expect(ConnectedEngineCodec.tryDecode(_request(flags: 1)), isNull);
    expect(
      ConnectedEngineCodec.tryDecode(_request(flags: 0, prefix: [])),
      isNotNull,
    );
    expect(
      ConnectedEngineCodec.tryDecode(_request(flags: 2, prefix: [])),
      isNotNull,
    );
    for (final phase in [1, 2]) {
      for (final flags in [1, 2, 3]) {
        expect(
          ConnectedEngineCodec.tryDecode(
            _request(phase: phase, flags: flags, prefix: []),
          ),
          isNull,
        );
      }
      expect(
        ConnectedEngineCodec.tryDecode(_request(phase: phase, flags: 0)),
        isNull,
      );
    }
  });

  test(
    'cancellation requires the exact version, kind, length and nonzero ID',
    () {
      final valid = Uint8List.fromList([1, 2, 0x12, 0x34, 0x56, 0x78]);
      final cancel =
          ConnectedEngineCodec.tryDecode(valid)! as ConnectedEngineCancel;
      expect(cancel.requestId, 0x78563412);
      for (final bytes in [
        [3, 2, 1, 0, 0, 0],
        [1, 3, 1, 0, 0, 0],
        [1, 2, 0, 0, 0, 0],
        [1, 2, 1, 0, 0],
        [1, 2, 1, 0, 0, 0, 0],
      ]) {
        expect(
          ConnectedEngineCodec.tryDecode(Uint8List.fromList(bytes)),
          isNull,
        );
      }
    },
  );

  test(
    'encodes the exact Ordered ready, disable, decline and result bytes',
    () {
      expect(ConnectedEngineCodec.encodeReady(), [1, 1]);
      expect(ConnectedEngineCodec.encodeDisable(), [1, 0]);
      expect(ConnectedEngineCodec.encodeDecline(0x78563412), [
        1,
        3,
        0x12,
        0x34,
        0x56,
        0x78,
      ]);
      expect(
        ConnectedEngineCodec.encodeResult(
          _decoded(),
          const ConnectedEngineResult(from: 52, to: 36),
        ),
        [1, 2, 0x12, 0x34, 0x56, 0x78, 52, 36, 0, 255],
      );
      for (final id in [-1, 0, 0x100000000]) {
        expect(
          () => ConnectedEngineCodec.encodeDecline(id),
          throwsFormatException,
        );
      }
    },
  );

  test('v2 bounds CPU and analysis separately and retains v1 framing', () {
    expect(ConnectedEngineCodec.progressiveCapabilityStateCode, 50);
    expect(ConnectedEngineCodec.encodeReady(progressive: true), [1, 4]);
    for (final purpose in [1, 2, 3]) {
      final ceiling = purpose == 2 ? 250 : 5000;
      final data = _changed({0: 2, 6: purpose, 14: 0, 15: 0});
      final view = ByteData.sublistView(data);
      view.setUint16(12, ceiling, Endian.little);
      final request =
          ConnectedEngineCodec.tryDecode(data)! as ConnectedEngineRequest;
      expect(request.wireVersion, 2);
      expect(request.maxTime.inMilliseconds, ceiling);
      const move = ConnectedEngineResult(from: 52, to: 36);
      final result = ConnectedEngineCodec.encodeResult(request, move);
      expect(result, [
        1,
        purpose == 2 ? 2 : 6,
        0x12,
        0x34,
        0x56,
        0x78,
        52,
        36,
        0,
        255,
      ]);
      if (purpose == 2) {
        expect(
          () => ConnectedEngineCodec.encodeResult(
            request,
            move,
            provisional: true,
          ),
          throwsFormatException,
        );
      } else {
        expect(
          ConnectedEngineCodec.encodeResult(
            request,
            move,
            provisional: true,
          )[1],
          5,
        );
      }
      view.setUint16(12, ceiling + 1, Endian.little);
      expect(ConnectedEngineCodec.tryDecode(data), isNull);
    }
    final cancel =
        ConnectedEngineCodec.tryDecode(Uint8List.fromList([2, 2, 1, 0, 0, 0]))!
            as ConnectedEngineCancel;
    expect(cancel.wireVersion, 2);
    expect(cancel.requestId, 1);
    expect(
      () => ConnectedEngineCodec.encodeResult(
        _decoded(),
        const ConnectedEngineResult(from: 52, to: 36),
        provisional: true,
      ),
      throwsFormatException,
    );
  });

  test(
    'v2 CPU includes depth only for evidence on a selected Classic move',
    () {
      final bytes = _changed({0: 2, 6: 2, 12: 250, 13: 0, 14: 0, 15: 0});
      ConnectedEngineRequest decode() =>
          ConnectedEngineCodec.tryDecode(bytes)! as ConnectedEngineRequest;
      for (final depth in [1, 4, 12, 15, 21]) {
        for (final full in [false, true]) {
          final move = ConnectedEngineResult(
            from: 9,
            to: 0,
            promotion: 113,
            cpuRoot: (completedDepth: depth, fullRoot: full),
          );
          final bounded = depth.clamp(1, 15);
          expect(ConnectedEngineCodec.encodeResult(decode(), move), [
            1,
            7,
            0x12,
            0x34,
            0x56,
            0x78,
            9 | ((bounded & 3) << 6),
            (bounded >> 2) << 6,
            full ? 241 : 113,
            255,
          ]);
        }
      }
      const unknown = ConnectedEngineResult(from: 52, to: 36);
      expect(ConnectedEngineCodec.encodeResult(decode(), unknown)[1], 2);
      const evidence = ConnectedEngineResult(
        from: 52,
        to: 36,
        cpuRoot: (completedDepth: 9, fullRoot: true),
      );
      bytes[0] = 1;
      expect(ConnectedEngineCodec.encodeResult(decode(), evidence)[1], 2);
      bytes[0] = 2;
      bytes[6] = 1;
      expect(ConnectedEngineCodec.encodeResult(decode(), evidence)[1], 6);
      expect(
        ConnectedEngineCodec.encodeResult(
          decode(),
          evidence,
          provisional: true,
        )[1],
        5,
      );
    },
  );

  test('result shape follows the requested phase and ASCII promotion codes', () {
    final classic = _decoded();
    final compound = _decoded(phase: 1);
    final placement = _decoded(phase: 2);
    for (final promotion in [0, 113, 114, 98, 110]) {
      expect(
        ConnectedEngineCodec.isValidResult(
          classic,
          ConnectedEngineResult(from: 8, to: 0, promotion: promotion),
        ),
        isTrue,
      );
    }
    for (final destination in [0, 63, 255]) {
      expect(
        ConnectedEngineCodec.isValidResult(
          compound,
          ConnectedEngineResult(from: 52, to: 36, duckDestination: destination),
        ),
        isTrue,
        reason:
            'The board validates king capture when a compound result omits the Duck.',
      );
    }
    const duckOnly = ConnectedEngineResult(
      from: 255,
      to: 255,
      duckDestination: 27,
    );
    expect(ConnectedEngineCodec.encodeResult(placement, duckOnly), [
      1,
      2,
      0x12,
      0x34,
      0x56,
      0x78,
      255,
      255,
      0,
      27,
    ]);
    for (final invalid in [
      const ConnectedEngineResult(from: -1, to: 0),
      const ConnectedEngineResult(from: 0, to: 64),
      const ConnectedEngineResult(from: 0, to: 0),
      const ConnectedEngineResult(from: 255, to: 255),
      const ConnectedEngineResult(from: 52, to: 36, promotion: 1),
      const ConnectedEngineResult(from: 52, to: 36, promotion: 81),
      const ConnectedEngineResult(from: 52, to: 36, duckDestination: 27),
    ]) {
      expect(
        () => ConnectedEngineCodec.encodeResult(classic, invalid),
        throwsFormatException,
      );
    }
    for (final destination in [-1, 64, 254, 256]) {
      expect(
        ConnectedEngineCodec.isValidResult(
          compound,
          ConnectedEngineResult(from: 52, to: 36, duckDestination: destination),
        ),
        isFalse,
      );
    }
    for (final invalid in [
      const ConnectedEngineResult(from: 255, to: 255),
      const ConnectedEngineResult(from: 52, to: 36, duckDestination: 27),
      const ConnectedEngineResult(
        from: 255,
        to: 255,
        promotion: 113,
        duckDestination: 27,
      ),
    ]) {
      expect(
        () => ConnectedEngineCodec.encodeResult(placement, invalid),
        throwsFormatException,
      );
    }
  });
}
