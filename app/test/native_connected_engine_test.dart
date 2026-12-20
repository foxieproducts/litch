import 'dart:io';

import 'package:flutter_test/flutter_test.dart';
import 'package:litch_mobile/src/engine/native_connected_engine.dart';
import 'package:litch_mobile/src/services/connected_engine_provider.dart';

ConnectedEngineRequest _request({
  required int version,
  required int budgetMs,
}) => ConnectedEngineRequest(
  requestId: 1,
  wireVersion: version,
  purpose: ConnectedEnginePurpose.manualHint,
  phase: ConnectedEnginePhase.classic,
  fen: 'r1bqkb1r/pppp1ppp/2n2n2/4p3/2B1P3/5N2/PPPP1PPP/RNBQK2R w KQkq - 4 4',
  selectedLevel: 11,
  effectiveLevel: 11,
  maxTime: Duration(milliseconds: budgetMs),
  minCalcTime: const Duration(milliseconds: 250),
  maxNodes: 0,
  maxDepth: 0,
  firstRootReserve: 0,
  seed: 1,
  clock: 4,
);

void main() {
  final current = Platform.environment['LITCH_VIRTUAL_NATIVE_ENGINE'];
  test(
    'native v2 streams completed roots and settles cancellation',
    () async {
      final engine = NativeConnectedEngine.tryOpen(localLibraryPath: current)!;
      addTearDown(engine.close);
      expect(engine.supportsProgressive, isTrue);
      final run =
          engine.start(_request(version: 2, budgetMs: 1500))
              as ProgressiveConnectedEngineSearch;
      final snapshots = run.refinements.toList();
      final finalMove = await run.result;
      expect(finalMove, isNotNull);
      final earlier = await snapshots;
      expect(earlier, isNotEmpty);
      for (final move in [...earlier, finalMove!]) {
        expect(move.from, inInclusiveRange(0, 63));
        expect(move.to, inInclusiveRange(0, 63));
        expect(move.duckDestination, 255);
      }
      final cancelled = engine.start(_request(version: 2, budgetMs: 5000));
      cancelled.cancel();
      expect(await cancelled.result, isNull);
    },
    skip: current == null,
  );

  test(
    'native L11 CPU depth describes the selected legal Classic move',
    () async {
      final engine = NativeConnectedEngine.tryOpen(localLibraryPath: current)!;
      addTearDown(engine.close);
      final request = ConnectedEngineRequest(
        requestId: 2,
        wireVersion: 2,
        purpose: ConnectedEnginePurpose.cpu,
        phase: ConnectedEnginePhase.classic,
        fen: _request(version: 2, budgetMs: 250).fen,
        selectedLevel: 11,
        effectiveLevel: 11,
        maxTime: const Duration(milliseconds: 250),
        minCalcTime: Duration.zero,
        maxNodes: 20000,
        maxDepth: 8,
        firstRootReserve: 256,
        seed: 1,
      );
      final move = await engine.start(request).result;
      expect(move, isNotNull);
      expect(move!.cpuRoot?.fullRoot, isTrue);
      expect(move.cpuRoot!.completedDepth, greaterThan(0));
    },
    skip: current == null,
  );

  test(
    'native L11 CPU honors board work and declines an early clock stop',
    () async {
      final engine = NativeConnectedEngine.tryOpen(localLibraryPath: current)!;
      addTearDown(engine.close);
      expect(engine.supportsProgressive, isTrue);
      final request = ConnectedEngineRequest(
        requestId: 40,
        wireVersion: 2,
        purpose: ConnectedEnginePurpose.cpu,
        phase: ConnectedEnginePhase.classic,
        fen: 'rnbqkbnr/pppp1ppp/8/4p3/4P3/8/PPPP1PPP/RNBQKBNR w KQkq e6 0 2',
        selectedLevel: 11,
        effectiveLevel: 11,
        quickClassic: true,
        canonicalStart: true,
        openingPrefix: const [(from: 52, to: 36), (from: 12, to: 28)],
        maxTime: const Duration(milliseconds: 250),
        minCalcTime: Duration.zero,
        maxNodes: 67759,
        maxDepth: 16,
        firstRootReserve: 16384,
        seed: 1,
        clock: 0,
      );
      final move = await engine.start(request).result;
      if (move != null) {
        expect(move.from, inInclusiveRange(0, 63));
        expect(move.to, inInclusiveRange(0, 63));
        expect(move.from, isNot(move.to));
        expect(move.duckDestination, 255);
        expect(move.cpuRoot, isNotNull);
        expect(move.cpuRoot!.completedDepth, greaterThan(0));
      }

      final legacyWork = ConnectedEngineRequest(
        requestId: 41,
        wireVersion: 2,
        purpose: ConnectedEnginePurpose.cpu,
        phase: ConnectedEnginePhase.classic,
        fen: request.fen,
        selectedLevel: 11,
        effectiveLevel: 11,
        quickClassic: true,
        canonicalStart: true,
        openingPrefix: request.openingPrefix,
        maxTime: const Duration(milliseconds: 250),
        minCalcTime: Duration.zero,
        maxNodes: 1800000,
        maxDepth: 16,
        firstRootReserve: 16384,
        seed: 1,
        clock: 0,
      );
      final legacyMove = await engine.start(legacyWork).result;
      expect(legacyMove, isNotNull);
      expect(legacyMove!.from, inInclusiveRange(0, 63));
      expect(legacyMove.to, inInclusiveRange(0, 63));

      final timedOut = ConnectedEngineRequest(
        requestId: 42,
        wireVersion: 2,
        purpose: ConnectedEnginePurpose.cpu,
        phase: ConnectedEnginePhase.classic,
        fen: request.fen,
        selectedLevel: 11,
        effectiveLevel: 11,
        quickClassic: true,
        canonicalStart: true,
        openingPrefix: request.openingPrefix,
        maxTime: const Duration(milliseconds: 1),
        minCalcTime: Duration.zero,
        maxNodes: request.maxNodes,
        maxDepth: 16,
        firstRootReserve: 256,
        seed: 1,
        clock: 0,
      );
      expect(await engine.start(timedOut).result, isNull);
    },
    skip: current == null,
  );

  test(
    'sampled novice decisions omit depth from a different analyzed move',
    () async {
      final engine = NativeConnectedEngine.tryOpen(localLibraryPath: current)!;
      addTearDown(engine.close);
      var unknown = 0;
      for (var seed = 1; seed <= 12; seed++) {
        final request = ConnectedEngineRequest(
          requestId: seed,
          wireVersion: 2,
          purpose: ConnectedEnginePurpose.cpu,
          phase: ConnectedEnginePhase.classic,
          fen: 'rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1',
          selectedLevel: 1,
          effectiveLevel: 1,
          quickClassic: true,
          maxTime: const Duration(milliseconds: 250),
          minCalcTime: Duration.zero,
          maxNodes: 256,
          maxDepth: 1,
          firstRootReserve: 256,
          seed: seed,
        );
        final move = await engine.start(request).result;
        expect(move, isNotNull);
        if (move!.cpuRoot == null) unknown++;
      }
      expect(unknown, greaterThan(0));
    },
    skip: current == null,
  );

  final legacy = Platform.environment['LITCH_VIRTUAL_LEGACY_ENGINE'];
  test(
    'a native library with only v1 symbols still serves v1 work',
    () async {
      final engine = NativeConnectedEngine.tryOpen(localLibraryPath: legacy)!;
      addTearDown(engine.close);
      expect(engine.supportsProgressive, isFalse);
      expect(
        await engine.start(_request(version: 2, budgetMs: 1500)).result,
        isNull,
      );
      expect(
        await engine.start(_request(version: 1, budgetMs: 500)).result,
        isNotNull,
      );
    },
    skip: legacy == null,
  );
}
