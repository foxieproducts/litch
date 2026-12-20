import 'package:litch_mobile/src/screens/fen_preview_screen.dart';
import 'package:litch_mobile/src/models/game_archive.dart';
import 'package:litch_mobile/src/controllers/game_resume_controller.dart';
import 'package:litch_mobile/src/services/ble_game_resume_transport.dart';
import 'package:litch_mobile/src/services/game_resume_protocol.dart';
import 'package:litch_mobile/src/widgets/game_resume_scope.dart';
import 'package:litch_mobile/src/screens/game_resume_screen.dart';
import 'package:litch_mobile/src/models/game_resume_position.dart';
import 'package:litch_mobile/l10n/generated/app_localizations.dart';
import 'package:litch_mobile/src/services/physical_game_history_ingestion.dart';
import 'package:litch_mobile/src/services/game_library_repository.dart';
import 'package:litch_mobile/src/services/game_library_store.dart';
import 'package:litch_mobile/src/screens/game_library_screen.dart';
import 'package:litch_mobile/src/screens/post_game_review_screen.dart';
import 'package:litch_mobile/src/widgets/game_position_thumbnail.dart';
import 'dart:async';
import 'dart:io';
import 'dart:typed_data';

import 'package:flutter/material.dart';
import 'package:flutter/rendering.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:litch_mobile/src/controllers/litchcraft_controller.dart';
import 'package:litch_mobile/src/controllers/litchcraft_library.dart';
import 'package:litch_mobile/src/models/home_board_snapshot.dart';
import 'package:litch_mobile/src/models/board_physical_input_state.dart';
import 'package:litch_mobile/src/models/litchcraft_document_session.dart';
import 'package:litch_mobile/src/models/litchcraft_state.dart';
import 'package:litch_mobile/src/screens/litchcraft_screen.dart';
import 'package:litch_mobile/src/screens/connection_gate_screen.dart';
import 'package:litch_mobile/src/services/connection_session.dart';
import 'package:litch_mobile/src/services/connection_litchcraft_codec.dart';
import 'package:litch_mobile/src/services/connection_session_codec.dart';
import 'package:litch_mobile/src/services/litch_ble_service.dart';
import 'package:litch_mobile/src/services/litch_gatt_session.dart';
import 'package:litch_mobile/src/services/litch_control_protocol.dart';
import 'package:litch_mobile/src/services/litchcraft_protocol.dart';
import 'package:litch_mobile/src/widgets/home_chessboard.dart';
import 'package:litch_mobile/src/models/litch_piece_color.dart';
import 'package:litch_mobile/src/widgets/litchcraft_canvas.dart';
import 'package:shared_preferences/shared_preferences.dart';

import 'support/memory_ota_target_store.dart';
import 'virtual_litch/native_process.dart';
import 'virtual_litch/sdk_ble.dart';

const _boardId = 'virtual-litch-production';

class _Journey {
  _Journey(this.tester, this.ble)
    : service = LitchBleService(
        ble: ble,
        gattSessionFactory: ReactiveBleGattSessionFactory(ble),
        pendingOtaStore: MemoryOtaTargetStore(),
      ) {
    controller = LitchcraftController(
      service,
      monotonicMilliseconds: () => now,
    );
    library = LitchcraftLibrary(controller);
    tester.view.physicalSize = const Size(390, 844);
    tester.view.devicePixelRatio = 1;
    addTearDown(tester.view.resetPhysicalSize);
    addTearDown(tester.view.resetDevicePixelRatio);
  }

  bool _retired = false;
  final WidgetTester tester;
  final VirtualLitchGattBle ble;
  final LitchBleService service;
  late final LitchcraftController controller;
  late final LitchcraftLibrary library;
  int get now => tester.binding.clock.now().millisecondsSinceEpoch;

  Future<void> tick() async {
    await tester.pump();
    if (ble.hasPendingOperations) {
      await ble.flush(tester, maxOperations: 1);
    } else {
      await ble.command(tester, {
        'op': 'advance',
        'ms': 10,
      }, flushOperations: false);
      await tester.pump(const Duration(milliseconds: 10));
    }
  }

  Future<void> until(
    bool Function() done, {
    int budgetMs = 10000,
    void Function()? observeFrame,
  }) async {
    final start = now;
    while (!done() && now - start < budgetMs) {
      await tester.pump();
      observeFrame?.call();
      if (!done()) await tick();
      observeFrame?.call();
    }
    expect(done(), isTrue, reason: 'Mode journey exceeded $budgetMs ms');
  }

  Future<void> finish(Future<dynamic> work) async {
    var done = false;
    Object? failure;
    work.then<void>(
      (_) => done = true,
      onError: (Object error, StackTrace _) {
        failure = error;
        done = true;
      },
    );
    await until(() => done);
    if (failure != null) throw failure!;
  }

  Future<Map<String, dynamic>> frame() async =>
      (await ble.command(tester, {
            'op': 'frame',
          }, flushOperations: false))['frame']
          as Map<String, dynamic>;

  Future<Map<String, dynamic>> store([int index = 0]) async =>
      (await ble.command(tester, {
            'op': 'store_frame',
            'index': index,
          }, flushOperations: false))['store_frame']
          as Map<String, dynamic>;

  Future<void> boardMode(bool active) async {
    final start = now;
    var board = await frame();
    while (board['litchcraft_active'] != active && now - start < 10000) {
      await tick();
      board = await frame();
    }
    expect(board['litchcraft_active'], active);
    if (!active) expect(board['litchcraft_visible'], isFalse);
  }

  Future<void> mode(bool active, {int budgetMs = 10000}) async {
    final start = now;
    var board = await frame();
    while ((board['litchcraft_active'] != active ||
            controller.boardActive != active) &&
        now - start < budgetMs) {
      await tick();
      board = await frame();
    }
    expect(board['litchcraft_active'], active);
    expect(controller.boardActive, active, reason: controller.errorMessage);
    if (!active) expect(board['litchcraft_visible'], isFalse);
  }

  Future<void> connect() async {
    await ble.command(tester, {'op': 'hall', 'mask': '0000000000000000'});
    await ble.advance(tester, 1000);
    await finish(service.connect(_boardId));
    await finish(library.ready);
    ConnectionSession? session;
    await finish(
      service.openConnectionSession(_boardId).then((value) => session = value),
    );
    expect(session?.isActivated, isTrue);
    expect(session!.storeGuardEpochSupported, isTrue);
    final capabilities = service.deviceCapabilities(_boardId);
    expect(capabilities.explicitlyReported, isTrue);
    expect(capabilities.supportsConnectionSession, isTrue);
    expect(ble.discoveryCalls, greaterThan(0));
    expect(ble.qualifiedCalls, 0);
    expect(
      ble.writes.where((w) => w['channel'] == 'connection_session'),
      isNotEmpty,
    );
    expect(
      ble.writes
          .where((w) => w['channel'] == 'connection_session')
          .every((w) => (w['bytes'] as List<int>).first >> 4 == 4),
      isTrue,
      reason: 'This gate requires the current epoch, not the pre-session path',
    );
  }

  Future<void> seed({int frames = 2}) async {
    await finish(controller.enter());
    final source = LitchcraftDocumentSession(
      controller.documentSession.document,
    );
    while (source.document.frames.length < frames) {
      source.addFrame();
    }
    await finish(controller.replaceDocument(source.document));
    source.dispose();
    await until(
      () =>
          !controller.boardArtworkUnresolved &&
          !controller.pending &&
          controller.documentSession.document.frames.length == frames,
    );
    await finish(controller.selectAnimationFrame(0));
    expect(controller.usesFrameStoreDocument, isTrue);
    expect(
      controller.status,
      LitchcraftStatus.live,
      reason: controller.errorMessage,
    );
  }

  Future<void> button(int button, bool down) async {
    await ble.command(tester, {
      'op': 'button',
      'owner': 1,
      'button': button,
      'down': down,
    }, flushOperations: false);
    await ble.advance(tester, 30);
  }

  Future<void> chord() async {
    await button(5, true); // Physical X.
    await ble.advance(tester, 70);
    await button(6, true); // Physical O, inside the production chord window.
    await ble.advance(tester, 1500);
    await button(5, false);
    await button(6, false);
  }

  Future<void> paintAfterReturn({bool alreadyMounted = false}) async {
    expect(
      controller.status,
      LitchcraftStatus.live,
      reason: controller.errorMessage,
    );
    expect(
      controller.boardArtworkUnresolved,
      isFalse,
      reason: 'A confirmed document is required before remote paint',
    );
    if (!alreadyMounted) {
      await tester.pumpWidget(
        MaterialApp(
          home: Scaffold(
            body: LitchcraftScreen(controller: controller, library: library),
          ),
        ),
      );
    }
    await tester.pump();
    final selected = controller.documentSession.selectedFrameIndex;
    final rect = tester.getRect(find.byType(LitchcraftCanvasView));
    Offset at(int column) =>
        rect.topLeft +
        Offset(rect.width * (column + .5) / 8, rect.height * 3.5 / 8);
    final finger = await tester.startGesture(at(3));
    await tester.pump(const Duration(milliseconds: 16));
    await finger.moveTo(at(4));
    await tester.pump(const Duration(milliseconds: 16));
    await finger.up();
    await tester.pump();
    expect(
      controller.documentSession.document.frames[selected].emitters[108].color,
      controller.color,
    );
    await until(() => !controller.pending && !ble.hasPendingOperations);
    await ble.advance(tester, 5500);
    await until(() => !controller.pending && !ble.hasPendingOperations);
    final saved = await store(selected);
    expect(saved['dirty'], isFalse);
    final emitters = saved['emitters'] as List;
    expect((emitters[108] as List).first, controller.color);
    expect((emitters[112] as List).first, controller.color);
    expect(saved['selected_frame'], selected);
    expect(saved['playing'], isFalse);
    expect(
      controller.status,
      LitchcraftStatus.live,
      reason: controller.errorMessage,
    );
  }

  void checkpoint(String stage, Map<String, dynamic> board) {
    debugPrint(
      'MODE_ORDER $stage app_selected=${controller.selected} '
      'app_active=${controller.boardActive} native_active=${board['litchcraft_active']} '
      'app_eraser=${controller.eraser} native_eraser=${board['litchcraft_erasing']} '
      'occupancy=${board['occupancy']} display="${board['display']}" '
      'action=${board['required_action']} canvas_square27=${(board['board'] as List)[27]} next=paint-or-mode-change',
    );
  }

  Future<void> settle({bool expectStoreBatches = true}) async {
    if (_retired) return;
    _retired = true;
    await tester.pumpWidget(const SizedBox.shrink());
    library.dispose();
    controller.dispose();
    await ble.flush(tester);
    await finish(service.disconnect());
    expect(ble.qualifiedCalls, 0, reason: 'No UUID-only fallback is allowed');
    expect(ble.exactOperations, greaterThan(0));
    if (expectStoreBatches) {
      expect(
        ble.exactBatches,
        isNotEmpty,
        reason: 'Store bursts use the exact batch API',
      );
    }
  }

  Future<void> dispose() async {
    await settle();
    await ble.disposeJourney(tester, service);
  }
}

Iterable<LitchcraftV2Packet> _modePackets(
  Iterable<VirtualPacket> packets,
) sync* {
  final assembler = ConnectionLitchcraftAssembler();
  for (final packet in packets) {
    if (packet.channel != 'connection_session') continue;
    final shared = ConnectionSessionCodec.decode(
      Uint8List.fromList(packet.bytes),
    );
    if (shared?.kind != ConnectionSessionKind.object ||
        shared?.code != ConnectionLitchcraftCodec.receiptCode) {
      continue;
    }
    try {
      final bytes = assembler.accept(shared!.body);
      final domain = bytes == null ? null : LitchcraftV2Packet.decode(bytes);
      if (domain?.event == LitchcraftV2Protocol.frameStoreState) {
        yield domain!;
      }
    } on FormatException {
      // A capture may start after an unrelated response's first fragment.
    }
  }
}

void main() {
  setUp(() => SharedPreferences.setMockInitialValues({}));
  testWidgets(
    'saved game and FEN resume through virtual BLE',
    (tester) async {
      final temp = await tester.runAsync(
        () => Directory.systemTemp.createTemp('litch-resume-journey-'),
      );
      final repo = GameLibraryRepository(
        GameLibraryStore(Directory('${temp!.path}/library')),
      );
      final native = (await tester.runAsync(
        () => VirtualLitchProcess.start(
          2,
          true,
          hardwareV3: true,
          liveHistory: true,
        ),
      ))!;
      final ble = VirtualLitchGattBle(native, negotiatedMtu: 247);
      final journey = _Journey(tester, ble);
      final ingestion = PhysicalGameHistoryIngestion(
        bleService: journey.service,
        repository: repo,
        receiveDirectory: Directory('${temp.path}/receive'),
      );
      addTearDown(() async {
        await tester.pumpWidget(const SizedBox());
        await journey.finish(ingestion.close());
        await journey.settle(expectStoreBatches: false);
        await journey.finish(repo.close());
        await journey.dispose();
        await tester.runAsync(() => temp.delete(recursive: true));
      });
      await journey.connect();
      var occ = BigInt.parse('ffff00000000ffff', radix: 16);
      Future<void> hall(int ms) async {
        await ble.command(tester, {
          'op': 'hall',
          'mask': occ.toRadixString(16).padLeft(16, '0'),
        }, flushOperations: false);
        await ble.advance(tester, ms);
      }

      await hall(2500);
      for (final entry in {
        'P1_END_PIECE_WHEEL': 185,
        'P2_END_PIECE_WHEEL': 76,
        'VS_CPU_PLAYER': 2,
      }.entries) {
        await ble.confirmSetting(
          tester,
          journey.service,
          entry.key,
          entry.value,
        );
      }
      ingestion.start();
      for (final move in [(52, 36), (12, 28), (62, 45), (1, 18)]) {
        occ &= ~(BigInt.one << move.$1);
        await hall(100);
        occ |= BigInt.one << move.$2;
        await hall(2500);
      }
      await journey.until(
        () =>
            journey.service.latestHomeState?.position.fen ==
            'r1bqkbnr/pppp1ppp/2n5/4p3/4P3/5N2/PPPP1PPP/RNBQKB1R w KQkq - 2 3',
      );
      await journey.finish(journey.service.disconnect());
      await journey.finish(journey.service.connect(_boardId));
      await journey.until(() => journey.service.productReady);
      for (var i = 0; i < 500; i++) {
        await journey.tick();
      }
      await journey.finish(ingestion.idle);
      final snapshot = await tester.runAsync(repo.load);
      expect(snapshot, isNotNull);
      final saved = snapshot!.games.singleWhere(
        (a) =>
            a.currentPly >= 4 &&
            a.positions.last.fen ==
                'r1bqkbnr/pppp1ppp/2n5/4p3/4P3/5N2/PPPP1PPP/RNBQKB1R w KQkq - 2 3',
      );
      expect(saved.boardGameId, isNotNull);
      final original = saved.toJson();
      var nextResumeId = 12345;
      final resume = GameResumeController(
        BleGameResumeTransport(
          journey.service,
          archiveCurrent: ingestion.archiveCurrentForReplacement,
        ),
        nextRequestId: () => nextResumeId++,
      );
      addTearDown(resume.dispose);
      Iterable<ConnectionSessionPacket> packetsSince(int start) => ble.writes
          .skip(start)
          .where((write) => write['channel'] == 'connection_session')
          .map(
            (write) => ConnectionSessionCodec.decode(
              Uint8List.fromList(write['bytes'] as List<int>),
            ),
          )
          .whereType<ConnectionSessionPacket>();

      Future<void> approveAutomaticPlacement() async {
        final prepare = find.byKey(const ValueKey('resume-prepare'));
        final confirm = find.byKey(const ValueKey('resume-replace-confirm'));
        final before = ble.writes.length;
        expect(resume.state.automaticPlacement, isTrue);
        await tester.ensureVisible(prepare);
        await tester.tap(prepare);
        await tester.pump(const Duration(milliseconds: 300));
        expect(confirm, findsOneWidget);
        expect(
          packetsSince(before).where(
            (packet) =>
                (packet.kind == ConnectionSessionKind.ordered &&
                    packet.code == GameResumeProtocol.orderedOpcode &&
                    packet.body[4] != 0) ||
                (packet.kind == ConnectionSessionKind.object &&
                    packet.code == GameResumeProtocol.objectOpcode),
          ),
          isEmpty,
          reason: 'Prepare must wait for explicit replacement approval',
        );
        await tester.tap(confirm);
        await tester.pump();
      }

      Future<void> replaceMissingPieceAndVerifyReturn(String fen) async {
        expect(resume.state.phase, GameResumePhase.reconcile);
        expect(resume.canConfirmReturn, isFalse);
        final before = ble.writes.length;
        occ |= BigInt.one << 51;
        await hall(2000);
        await journey.until(
          () =>
              resume.state.phase == GameResumePhase.idle &&
              !resume.busy &&
              journey.service.latestHomeState?.position.fen == fen,
          budgetMs: 30000,
        );
        expect(
          packetsSince(before).where(
            (packet) =>
                packet.kind == ConnectionSessionKind.ordered &&
                packet.code == GameResumeProtocol.orderedOpcode &&
                packet.body[4] == 6,
          ),
          isEmpty,
          reason: 'The board must finish the return from the Hall scan alone',
        );
      }

      await tester.pumpWidget(
        GameResumeScope(
          controller: resume,
          bleService: journey.service,
          child: MaterialApp(
            localizationsDelegates: AppLocalizations.localizationsDelegates,
            supportedLocales: AppLocalizations.supportedLocales,
            home: GameLibraryScreen(repository: repo),
          ),
        ),
      );
      for (
        var i = 0;
        i < 100 && find.byType(GamePositionThumbnail).evaluate().isEmpty;
        i++
      ) {
        await tester.pump(const Duration(milliseconds: 20));
        await tester.runAsync(
          () => Future<void>.delayed(const Duration(milliseconds: 1)),
        );
      }
      expect(find.byType(GamePositionThumbnail), findsWidgets);
      await tester.tap(find.byType(GamePositionThumbnail).first);
      await tester.pump(const Duration(milliseconds: 400));
      for (
        var i = 0;
        i < 200 && find.byType(PostGameReviewScreen).evaluate().isEmpty;
        i++
      ) {
        await tester.pump(const Duration(milliseconds: 20));
        await tester.runAsync(
          () => Future<void>.delayed(const Duration(milliseconds: 1)),
        );
      }
      expect(find.byType(PostGameReviewScreen), findsOneWidget);
      final shown = tester.widget<PostGameReviewScreen>(
        find.byType(PostGameReviewScreen),
      );
      final reviewBoard = tester.widget<HomeChessboard>(
        find.byType(HomeChessboard),
      );
      expect(shown.archive.boardGameId, saved.boardGameId);
      expect(shown.archive.lineRevision, saved.lineRevision);
      expect(shown.archive.currentPly, saved.currentPly);
      expect(reviewBoard.snapshot.lastMoves?.mostRecent, HomeSide.black);
      expect(reviewBoard.snapshot.lastMoves?.black?.fromSquare, 1);
      expect(reviewBoard.snapshot.lastMoves?.black?.toSquare, 18);
      tester
          .widget<IconButton>(
            find
                .ancestor(
                  of: find.byIcon(Icons.screen_rotation_alt_outlined),
                  matching: find.byType(IconButton),
                )
                .first,
          )
          .onPressed!();
      await tester.pump();
      final rotatedBoard = tester.widget<HomeChessboard>(
        find.byType(HomeChessboard),
      );
      expect(
        rotatedBoard.viewFromOppositeEnd,
        isNot(reviewBoard.viewFromOppositeEnd),
      );
      expect(rotatedBoard.snapshot.lastMoves?.black?.toSquare, 18);
      expect(
        litchPieceAccentColor(reviewBoard.snapshot, whitePiece: true),
        litchWheelPreviewColor(76),
        reason: 'Review must retain logical P1 green from fixed end 2',
      );
      expect(
        litchPieceAccentColor(reviewBoard.snapshot, whitePiece: false),
        litchWheelPreviewColor(185),
        reason: 'Review must retain logical P2 purple from fixed end 1',
      );
      expect(shown.archive.appearance, isNotNull);
      expect(reviewBoard.snapshot.physicalStatus?.p1AtOppositeEnd, isTrue);
      await tester.tap(find.byKey(const ValueKey('review-previous-position')));
      await tester.pump();
      await tester.tap(find.byKey(const ValueKey('review-previous-position')));
      await tester.pump();
      await tester.ensureVisible(find.byKey(const ValueKey('resume-position')));
      expect(find.text('Play from here on Litch'), findsOneWidget);
      await tester.tap(find.byKey(const ValueKey('resume-position')));
      await tester.pump();
      await tester.pump(const Duration(milliseconds: 400));
      expect(find.byType(GameResumeScreen), findsOneWidget);
      await journey.until(
        () => resume.state.phase == GameResumePhase.idle && !resume.busy,
      );
      await tester.pump();
      expect(find.text(saved.positions[2].fen), findsOneWidget);
      expect(find.text('Play on this device'), findsNothing);
      await approveAutomaticPlacement();
      await journey.until(
        () => resume.state.phase == GameResumePhase.setup && !resume.busy,
        budgetMs: 30000,
      );
      await journey.finish(resume.suspendToCraft());
      await journey.until(
        () => resume.state.phase == GameResumePhase.craft && !resume.busy,
        budgetMs: 30000,
      );
      occ &= ~(BigInt.one << 51);
      await hall(1000);
      await journey.finish(resume.returnFromCraft());
      await journey.until(
        () => resume.state.phase == GameResumePhase.setup && !resume.busy,
        budgetMs: 30000,
      );
      final generationBeforeReconnect = journey.service.connectionSessionToken;
      final writesBeforeReconnect = ble.writes.length;
      await journey.finish(journey.service.disconnect());
      await journey.finish(journey.service.connect(_boardId));
      await journey.until(() => journey.service.productReady);
      await journey.until(
        () => resume.state.phase == GameResumePhase.setup && !resume.busy,
        budgetMs: 15000,
      );
      expect(
        journey.service.connectionSessionToken,
        greaterThan(generationBeforeReconnect),
      );
      expect(resume.state.phase, GameResumePhase.setup);
      expect(resume.state.requestId, 12345);
      expect(resume.state.automaticPlacement, isTrue);
      expect(resume.canCommit, false);
      final resumedBoard = tester.widget<HomeChessboard>(
        find.descendant(
          of: find.byType(GameResumeScreen),
          matching: find.byType(HomeChessboard),
        ),
      );
      expect(resumedBoard.snapshot.p1PieceWheel, 185);
      expect(resumedBoard.snapshot.p2PieceWheel, 76);
      final reconnectPackets = packetsSince(writesBeforeReconnect).toList();
      final resumeCommands = reconnectPackets
          .where(
            (packet) =>
                packet.kind == ConnectionSessionKind.ordered &&
                packet.code == 29,
          )
          .map((packet) => packet.body[4])
          .toList();
      expect(resumeCommands, [0], reason: 'reconnect only reads status');
      expect(
        reconnectPackets.where(
          (packet) =>
              packet.kind == ConnectionSessionKind.object &&
              packet.code == 0x46,
        ),
        isEmpty,
        reason: 'reconnect must not replay Game Resume prepare Objects',
      );
      occ = BigInt.parse('ffef00101000efff', radix: 16);
      await hall(2000);
      await journey.until(
        () => resume.state.phase == GameResumePhase.committed && !resume.busy,
        budgetMs: 30000,
      );
      GameArchive? branch;
      await journey.finish(
        ingestion.archiveCurrentForReplacement(_boardId).then((v) {
          branch = v;
        }),
      );
      expect(branch, isNotNull);
      expect(branch!.boardGameId, isNot(saved.boardGameId));
      expect(branch!.currentPly, 0);
      expect(branch!.positions.first.fen, saved.positions[2].fen);

      occ &= ~(BigInt.one << 62);
      await hall(100);
      occ |= BigInt.one << 45;
      await hall(2500);
      await journey.until(
        () =>
            journey.service.latestHomeState?.position.fen.startsWith(
              'rnbqkbnr/pppp1ppp/8/4p3/4P3/5N2/',
            ) ==
            true,
      );
      expect(
        journey.service.latestHomeState!.position.fen,
        'rnbqkbnr/pppp1ppp/8/4p3/4P3/5N2/PPPP1PPP/RNBQKB1R b KQkq - 1 2',
      );
      occ &= ~(BigInt.one << 1);
      await hall(100);
      occ |= BigInt.one << 18;
      await hall(2500);
      await journey.until(
        () =>
            journey.service.latestHomeState?.position.fen ==
            'r1bqkbnr/pppp1ppp/2n5/4p3/4P3/5N2/PPPP1PPP/RNBQKB1R w KQkq - 2 3',
      );
      GameArchive? preserved;
      await journey.finish(
        repo.findByBoardGameId(saved.boardGameId!).then((v) {
          preserved = v;
        }),
      );
      final preservedContent = preserved!.toJson()
        ..remove('updatedAt')
        ..remove('status');
      final originalContent = Map<String, dynamic>.from(original)
        ..remove('updatedAt')
        ..remove('status');
      expect(preservedContent, originalContent);
      const enteredFen =
          'r1bqkbnr/pppp1ppp/2n5/4p3/4P3/5N2/PPPP1PPP/NRBQKB1R w Kkq - 8 22';
      await tester.pumpWidget(
        GameResumeScope(
          controller: resume,
          child: MaterialApp(
            localizationsDelegates: AppLocalizations.localizationsDelegates,
            supportedLocales: AppLocalizations.supportedLocales,
            key: const ValueKey('fen-app'),
            home: const FenPreviewScreen(),
          ),
        ),
      );
      await tester.enterText(
        find.byKey(const ValueKey('fen-preview-field')),
        enteredFen,
      );
      await tester.tap(find.byKey(const ValueKey('fen-preview-validate')));
      await tester.pump();
      await tester.ensureVisible(find.byKey(const ValueKey('resume-position')));
      expect(find.text('Play from here on Litch'), findsOneWidget);
      await tester.tap(find.byKey(const ValueKey('resume-position')));
      await tester.pump();
      await tester.pump(const Duration(milliseconds: 400));
      await journey.until(
        () => resume.state.phase == GameResumePhase.committed && !resume.busy,
      );
      await tester.pump();
      expect(find.text('Play on this device'), findsNothing);
      final completeFenPlacement = occ;
      occ &= ~(BigInt.one << 51);
      await hall(1000);
      await approveAutomaticPlacement();
      await journey.until(
        () => resume.state.phase == GameResumePhase.setup && !resume.busy,
        budgetMs: 30000,
      );
      expect(resume.state.automaticPlacement, isTrue);
      expect(resume.state.occupancyMatches, isFalse);
      expect(resume.canCommit, isFalse);
      occ = completeFenPlacement;
      await hall(2000);
      await journey.until(
        () => resume.state.phase == GameResumePhase.committed && !resume.busy,
        budgetMs: 30000,
      );
      await journey.until(
        () => journey.service.latestHomeState?.position.fen == enteredFen,
        budgetMs: 30000,
      );
      await journey.finish(resume.suspendToCraft());
      await journey.until(
        () => resume.state.phase == GameResumePhase.craft && !resume.busy,
        budgetMs: 30000,
      );
      occ &= ~(BigInt.one << 51);
      await hall(1000);
      await journey.finish(resume.returnFromCraft());
      await journey.until(
        () => resume.state.phase == GameResumePhase.reconcile && !resume.busy,
        budgetMs: 30000,
      );
      await replaceMissingPieceAndVerifyReturn(enteredFen);
      await journey.finish(
        resume.prepare(GameResumePosition.fromArchive(saved, 2)),
      );
      await journey.until(
        () => resume.state.phase == GameResumePhase.setup && !resume.busy,
        budgetMs: 30000,
      );
      occ &= ~(BigInt.one << 51);
      await hall(1000);
      await journey.finish(resume.cancel());
      await journey.until(
        () => resume.state.phase == GameResumePhase.reconcile && !resume.busy,
        budgetMs: 30000,
      );
      await replaceMissingPieceAndVerifyReturn(enteredFen);

      await journey.finish(ingestion.close());
      await journey.settle(expectStoreBatches: false);
      await tester.pumpWidget(const SizedBox());
      await journey.finish(repo.close());
      final offline = GameLibraryRepository(
        GameLibraryStore(Directory('${temp.path}/library')),
      );

      final reopened = (await tester.runAsync(
        () => offline.findByBoardGameId(saved.boardGameId!),
      ))!;
      expect(reopened.appearance!.toJson(), saved.appearance!.toJson());
      expect(reopened.positions.last.fen, saved.positions.last.fen);
      await tester.pumpWidget(
        MaterialApp(
          localizationsDelegates: AppLocalizations.localizationsDelegates,
          supportedLocales: AppLocalizations.supportedLocales,
          home: GameLibraryScreen(repository: offline),
        ),
      );
      final originalThumbnail = find.byKey(
        ValueKey('game-thumbnail-${saved.libraryId}'),
      );
      for (var i = 0; i < 200 && originalThumbnail.evaluate().isEmpty; i++) {
        await tester.pump(const Duration(milliseconds: 20));
        await tester.runAsync(
          () => Future<void>.delayed(const Duration(milliseconds: 1)),
        );
      }
      expect(originalThumbnail, findsOneWidget);
      final dynamic thumbnailPainter = tester
          .widget<CustomPaint>(originalThumbnail)
          .painter;
      expect(thumbnailPainter.whiteColor, litchWheelPreviewColor(76));
      expect(thumbnailPainter.blackColor, litchWheelPreviewColor(185));
      await tester.tap(originalThumbnail);
      await tester.pump(const Duration(milliseconds: 400));
      for (
        var i = 0;
        i < 200 && find.byType(HomeChessboard).evaluate().isEmpty;
        i++
      ) {
        await tester.pump(const Duration(milliseconds: 20));
        await tester.runAsync(
          () => Future<void>.delayed(const Duration(milliseconds: 1)),
        );
      }
      final offlineBoard = tester.widget<HomeChessboard>(
        find.byType(HomeChessboard),
      );
      expect(
        litchPieceAccentColor(offlineBoard.snapshot, whitePiece: true),
        litchWheelPreviewColor(76),
      );
      expect(
        litchPieceAccentColor(offlineBoard.snapshot, whitePiece: false),
        litchWheelPreviewColor(185),
      );
      await tester.pumpWidget(const SizedBox());
      await journey.finish(offline.close());
    },
    skip: Platform.environment['LITCH_VIRTUAL_BRIDGE'] == null,
  );

  testWidgets(
    'Craft and Play preserve artwork and the held game across partial placement',
    (tester) async {
      final semantics = tester.ensureSemantics();
      final temp = (await tester.runAsync(
        () => Directory.systemTemp.createTemp('litch-craft-return-'),
      ))!;
      final native = (await tester.runAsync(
        () => VirtualLitchProcess.start(
          1,
          false,
          hardwareV3: true,
          liveHistory: true,
        ),
      ))!;
      final ble = VirtualLitchGattBle(native, negotiatedMtu: 247);
      final journey = _Journey(tester, ble);
      final repository = GameLibraryRepository(
        GameLibraryStore(Directory('${temp.path}/library')),
      );
      final ingestion = PhysicalGameHistoryIngestion(
        bleService: journey.service,
        repository: repository,
        receiveDirectory: Directory('${temp.path}/receive'),
      );
      var nextId = 100;
      final resume = GameResumeController(
        BleGameResumeTransport(
          journey.service,
          archiveCurrent: ingestion.archiveCurrentForReplacement,
        ),
        nextRequestId: () => nextId++,
      );
      addTearDown(() async {
        await tester.pumpWidget(const SizedBox.shrink());
        resume.dispose();
        await journey.finish(ingestion.close());
        await journey.settle(expectStoreBatches: false);
        await journey.finish(repository.close());
        await journey.dispose();
        await tester.runAsync(() => temp.delete(recursive: true));
      });
      await journey.connect();
      await journey.seed();
      await journey.finish(journey.controller.leave());
      final beforeClear = journey.controller.documentSession.document;
      final mapping = ((await journey.frame())['logical_to_physical'] as List)
          .cast<int>();
      Future<void> hall(BigInt logical, int ms) async {
        var physical = BigInt.zero;
        for (var square = 0; square < 64; square++) {
          if ((logical & (BigInt.one << square)) != BigInt.zero) {
            physical |= BigInt.one << mapping[square];
          }
        }
        await ble.command(tester, {
          'op': 'hall',
          'mask': physical.toRadixString(16).padLeft(16, '0'),
        }, flushOperations: false);
        await ble.advance(tester, ms);
      }

      ingestion.start();
      final opening = BigInt.parse('ffff00000000ffff', radix: 16);
      final lifted = opening & ~(BigInt.one << 52);
      final target = lifted | (BigInt.one << 36);
      await hall(opening, 2500);
      await hall(lifted, 100);
      await hall(target, 2500);
      await journey.finish(
        journey.service.requestCurrentHomeStateSnapshot(_boardId),
      );
      final fen = journey.service.latestHomeState!.position.fen;
      expect(fen, contains('4P3/8/PPPP1PPP/RNBQKBNR b'));
      await tester.pumpWidget(
        GameResumeScope(
          controller: resume,
          bleService: journey.service,
          child: MaterialApp(
            home: LitchMainScaffold(
              bleService: journey.service,
              boardId: _boardId,
              boards: const [],
              onDisconnect: journey.service.disconnect,
              craftController: journey.controller,
              craftLibrary: journey.library,
              initialPageIndex: 1,
              loadAppConsolePreference: () async => false,
              firmwarePageBuilder: (_, _, _, _, _) => const SizedBox.shrink(),
            ),
          ),
        ),
      );
      Future<void> tab(String name) async {
        final button = find.byKey(ValueKey('main-destination-$name'));
        await journey.until(() => button.evaluate().isNotEmpty);
        await tester.tap(button);
        await tester.pump();
      }

      final editorCanvas = find.byType(LitchcraftCanvasView);
      final toolbar = find.byKey(const ValueKey('craft-toolbar'));
      void expectStableEditor(String phase) {
        expect(
          editorCanvas,
          findsOneWidget,
          reason: 'The real canvas must stay mounted during $phase.',
        );
        expect(
          toolbar,
          findsOneWidget,
          reason: 'The real tools must stay mounted during $phase.',
        );
        expect(
          find.byKey(const ValueKey('craft-connecting-game')),
          findsNothing,
          reason: 'No full-workspace connection placeholder is allowed.',
        );
        expect(
          find.text('Connecting your canvas…'),
          findsNothing,
          reason: 'Transient preparation must not replace editor status.',
        );
        expect(
          find.text('Preparing artwork…'),
          findsNothing,
          reason: 'Delayed preparation must not replace the real editor.',
        );
      }

      final clear = find.byKey(const ValueKey('craft-clear-board'));
      Future<void> craft({required bool occupied}) async {
        await tab('craft');
        var sampledTransitionFrames = 0;
        Element? transitionCanvas;
        Element? transitionToolbar;
        void sampleTransitionFrame() {
          if (journey.controller.preparingGameForCraft ||
              journey.controller.clearingBoardForCraft) {
            sampledTransitionFrames++;
            expectStableEditor('Craft preparation or occupied setup');
            final currentCanvas = tester.element(editorCanvas);
            final currentToolbar = tester.element(toolbar);
            transitionCanvas ??= currentCanvas;
            transitionToolbar ??= currentToolbar;
            expect(
              identical(currentCanvas, transitionCanvas),
              isTrue,
              reason: 'Preparation must keep one real canvas element.',
            );
            expect(
              identical(currentToolbar, transitionToolbar),
              isTrue,
              reason: 'Preparation must keep one real tools element.',
            );
          }
        }

        sampleTransitionFrame();
        await journey.until(
          () =>
              resume.state.phase == GameResumePhase.craft &&
              journey.controller.boardActive &&
              !journey.controller.pending &&
              journey.controller.clearingBoardForCraft == occupied,
          budgetMs: 30000,
          observeFrame: sampleTransitionFrame,
        );
        expect(
          sampledTransitionFrames,
          greaterThan(0),
          reason: 'The test must observe a preparation/occupied frame.',
        );
        await tester.pump();
        expect(
          find.byKey(const ValueKey('craft-game-entry-choice')),
          findsNothing,
        );
        expect(clear, occupied ? findsOneWidget : findsNothing);
        expectStableEditor('settled ${occupied ? 'occupied' : 'empty'} setup');
        if (occupied) {
          final dialog = find.byKey(
            const ValueKey('craft-occupied-board-dialog'),
          );
          expect(dialog, findsOneWidget);
          final canvasElement = tester.element(editorCanvas);
          final toolbarElement = tester.element(toolbar);
          final messageRect = tester
              .getRect(clear)
              .expandToInclude(
                tester.getRect(
                  find.byKey(const ValueKey('craft-use-app-only')),
                ),
              );
          final viewport = tester.getSize(
            find.byKey(const ValueKey('main-pages')),
          );
          expect(
            messageRect.height,
            lessThan(viewport.height * .6),
            reason: 'The occupied prompt content must stay compact.',
          );
          expect(
            messageRect.width,
            lessThan(viewport.width * .9),
            reason: 'The occupied prompt content must not span the editor.',
          );
          expect(
            editorCanvas.hitTestable(),
            findsNothing,
            reason:
                'The occupied notice must block pointer input to the canvas.',
          );
          final root = tester
              .renderObject(editorCanvas)
              .owner!
              .semanticsOwner!
              .rootSemanticsNode!;
          var effectsSemanticsExposed = false;
          void visitSemantics(SemanticsNode node) {
            if (node.getSemanticsData().label.contains('Effects')) {
              effectsSemanticsExposed = true;
            }
            node.visitChildren((child) {
              visitSemantics(child);
              return true;
            });
          }

          visitSemantics(root);
          expect(
            effectsSemanticsExposed,
            isFalse,
            reason: 'The notice must block background tool semantics.',
          );
          final focused = FocusManager.instance.primaryFocus?.context;
          var focusInWorkspace = false;
          focused?.visitAncestorElements((element) {
            if (identical(element, canvasElement) ||
                identical(element, toolbarElement)) {
              focusInWorkspace = true;
              return false;
            }
            return true;
          });
          expect(
            focusInWorkspace,
            isFalse,
            reason: 'Keyboard focus must stay outside the dimmed editor.',
          );
          final documentBeforeBlockedTap =
              journey.controller.documentSession.document;
          final writesBeforeBlockedTap = ble.writes.length;
          await tester.tapAt(tester.getRect(editorCanvas).center);
          await tester.pump();
          expect(
            sameLitchcraftDocument(
              journey.controller.documentSession.document,
              documentBeforeBlockedTap,
            ),
            isTrue,
            reason: 'Blocked taps must not edit the document.',
          );
          expect(
            ble.writes.length,
            writesBeforeBlockedTap,
            reason: 'Blocked taps must not send board commands.',
          );
          expect(
            identical(tester.element(editorCanvas), canvasElement),
            isTrue,
          );
          expect(identical(tester.element(toolbar), toolbarElement), isTrue);
          expect(
            identical(canvasElement, transitionCanvas),
            isTrue,
            reason: 'The occupied overlay must preserve the transition canvas.',
          );
          expect(
            identical(toolbarElement, transitionToolbar),
            isTrue,
            reason: 'The occupied overlay must preserve the transition tools.',
          );
        }
      }

      Future<void> play() async {
        await tab('play');
        await journey.until(
          () =>
              resume.state.phase == GameResumePhase.reconcile &&
              !journey.controller.selected &&
              !journey.controller.boardActive,
        );
        expect(find.textContaining('not confirmed exit'), findsNothing);
      }

      await craft(occupied: true);
      final holdId = resume.state.requestId;
      await hall(BigInt.one << 36, 120);
      await hall(BigInt.one << 30, 120);
      expect(journey.controller.clearingBoardForCraft, isTrue);
      await hall(BigInt.zero, 300);
      await journey.until(() => !journey.controller.clearingBoardForCraft);
      expect(
        sameLitchcraftDocument(
          journey.controller.documentSession.document,
          beforeClear,
        ),
        isTrue,
        reason: 'Moving a piece while clearing must not paint the artwork.',
      );
      await hall(BigInt.one << 30, 300);
      await hall(BigInt.zero, 300);
      await journey.until(
        () => !sameLitchcraftDocument(
          journey.controller.documentSession.document,
          beforeClear,
        ),
      );
      expect(journey.controller.clearingBoardForCraft, isFalse);
      final art = journey.controller.documentSession.document;
      await play();
      await hall(BigInt.one << 52, 250);
      await hall(BigInt.zero, 250);
      await craft(occupied: false);
      expect(resume.state.requestId, holdId);
      expect(
        sameLitchcraftDocument(
          journey.controller.documentSession.document,
          art,
        ),
        isTrue,
      );
      await play();
      await hall(BigInt.one << 36, 250);
      await craft(occupied: true);
      expect(resume.state.requestId, holdId);
      await hall(BigInt.zero, 300);
      await journey.until(() => !journey.controller.clearingBoardForCraft);
      await play();
      await hall(target, 2500);
      await journey.until(
        () => resume.state.phase == GameResumePhase.idle && !resume.busy,
      );
      expect(journey.service.latestHomeState!.position.fen, fen);
      await craft(occupied: true);
      expect(resume.state.requestId, isNot(holdId));

      // Leave a manually staged position on the board and start a fresh app
      // connection. No local request/draft from the first app authorizes Commit.
      await hall(BigInt.zero, 300);
      await play();
      await hall(target, 2500);
      await journey.until(() => resume.state.phase == GameResumePhase.idle);
      await journey.finish(resume.prepare(GameResumePosition.fromFen(fen)));
      expect(resume.state.phase, GameResumePhase.setup);
      final stagedId = resume.state.requestId;
      await hall(BigInt.one << 36, 200);
      await tester.pumpWidget(const SizedBox.shrink());
      await journey.finish(journey.library.flush());
      await journey.finish(journey.service.disconnect());
      final coldBle = VirtualLitchGattBle(native, negotiatedMtu: 247);
      final cold = _Journey(tester, coldBle);
      final coldHistory = PhysicalGameHistoryIngestion(
        bleService: cold.service,
        repository: repository,
        receiveDirectory: Directory('${temp.path}/reconnect'),
      );
      final coldResume = GameResumeController(
        BleGameResumeTransport(
          cold.service,
          archiveCurrent: coldHistory.archiveCurrentForReplacement,
        ),
      );
      try {
        await cold.finish(cold.service.connect(_boardId));
        await cold.until(() => cold.service.productReady);
        coldHistory.start();
        await cold.finish(coldResume.refresh());
        expect(coldResume.state.phase, GameResumePhase.setup);
        expect(coldResume.requestId, isNull);
        // The partially restored piece was removed before tapping Craft.
        await coldBle.command(tester, {
          'op': 'hall',
          'mask': '0000000000000000',
        });
        await coldBle.advance(tester, 300);
        await tester.pumpWidget(
          GameResumeScope(
            controller: coldResume,
            bleService: cold.service,
            child: MaterialApp(
              home: LitchMainScaffold(
                bleService: cold.service,
                boardId: _boardId,
                boards: const [],
                onDisconnect: cold.service.disconnect,
                craftController: cold.controller,
                craftLibrary: cold.library,
                loadAppConsolePreference: () async => false,
                firmwarePageBuilder: (_, _, _, _, _) => const SizedBox.shrink(),
              ),
            ),
          ),
        );
        final openCraft = find.byKey(const ValueKey('main-destination-craft'));
        await cold.until(() => openCraft.evaluate().isNotEmpty);
        await tester.tap(openCraft);
        await cold.until(
          () =>
              cold.controller.boardActive &&
              !cold.controller.pending &&
              coldResume.state.phase == GameResumePhase.craft,
        );
        expect(coldResume.state.requestId, stagedId);
        expect(cold.controller.clearingBoardForCraft, isFalse);
        expect(
          sameLitchcraftDocument(cold.controller.documentSession.document, art),
          isTrue,
        );
        expect(coldResume.requestId, isNull);
        await tester.tap(find.byKey(const ValueKey('main-destination-play')));
        await cold.until(
          () =>
              coldResume.state.phase == GameResumePhase.setup &&
              !cold.controller.selected,
        );
        expect(coldResume.state.requestId, stagedId);
        expect(coldResume.canCommit, isFalse);
      } finally {
        await tester.pumpWidget(const SizedBox.shrink());
        coldResume.dispose();
        await cold.finish(coldHistory.close());
        await cold.settle(expectStoreBatches: false);
        await coldBle.finishTesterWork(tester, cold.service.dispose());
        await cold.finish(coldBle.close());
      }
      semantics.dispose();
    },
    skip: Platform.environment['LITCH_VIRTUAL_BRIDGE'] == null,
  );

  for (final scenario in [
    'untimed-clear',
    'timed-clear',
    'timed-quick-app-only',
    'timed-quick-back',
    'timed-delayed-status',
  ]) {
    final timed = scenario != 'untimed-clear';
    final quickExit = scenario.startsWith('timed-quick-');
    testWidgets(
      'occupied $scenario Craft entry stays protected while Play pieces are removed',
      (tester) async {
        final temp = (await tester.runAsync(
          () => Directory.systemTemp.createTemp('litch-craft-entry-fast-'),
        ))!;
        final native = (await tester.runAsync(
          () => VirtualLitchProcess.start(
            1,
            false,
            hardwareV3: true,
            liveHistory: true,
          ),
        ))!;
        final ble = VirtualLitchGattBle(native, negotiatedMtu: 247);
        final journey = _Journey(tester, ble);
        final repository = GameLibraryRepository(
          GameLibraryStore(Directory('${temp.path}/library')),
        );
        final ingestion = PhysicalGameHistoryIngestion(
          bleService: journey.service,
          repository: repository,
          receiveDirectory: Directory('${temp.path}/receive'),
        );
        var archiveCalls = 0;
        final archiveWork = <Future<void>>[];
        var nextId = 300;
        final resume = GameResumeController(
          BleGameResumeTransport(
            journey.service,
            archiveCurrent: (id) {
              archiveCalls++;
              final work = ingestion.archiveCurrentForReplacement(id);
              archiveWork.add(
                work.then<void>(
                  (_) {},
                  onError: (Object error, StackTrace stackTrace) {},
                ),
              );
              return work;
            },
          ),
          nextRequestId: () => nextId++,
        );
        addTearDown(() async {
          await journey.finish(resume.waitUntilIdle());
          if (archiveWork.isNotEmpty) {
            await journey.finish(Future.wait(archiveWork));
          }
          await journey.finish(ingestion.idle);
          await tester.pumpWidget(const SizedBox.shrink());
          resume.dispose();
          await journey.finish(ingestion.close());
          await journey.settle(expectStoreBatches: false);
          await journey.finish(repository.close());
          await journey.dispose();
          await tester.runAsync(() => temp.delete(recursive: true));
        });

        await journey.connect();
        await journey.seed();
        await journey.finish(journey.controller.leave());
        if (timed) {
          await ble.confirmSetting(tester, journey.service, 'TIMER', 1);
        }
        final mapping = ((await journey.frame())['logical_to_physical'] as List)
            .cast<int>();
        Future<void> hall(BigInt logical, int ms) async {
          var physical = BigInt.zero;
          for (var square = 0; square < 64; square++) {
            if ((logical & (BigInt.one << square)) != BigInt.zero) {
              physical |= BigInt.one << mapping[square];
            }
          }
          await ble.command(tester, {
            'op': 'hall',
            'mask': physical.toRadixString(16).padLeft(16, '0'),
          }, flushOperations: false);
          await ble.advance(tester, ms);
        }

        ingestion.start();
        final opening = BigInt.parse('ffff00000000ffff', radix: 16);
        final target = (opening & ~(BigInt.one << 52)) | (BigInt.one << 36);
        await hall(opening, 2500);
        await hall(opening & ~(BigInt.one << 52), 100);
        await hall(target, 2500);
        await journey.finish(
          journey.service.requestCurrentHomeStateSnapshot(_boardId),
        );
        final home = journey.service.latestHomeState!;
        final fen = home.position.fen;
        final clock = home.clockStatus;
        final document = journey.controller.documentSession.document;
        expect(fen, contains('4P3/8/PPPP1PPP/RNBQKBNR b'));
        expect(clock?.enabled, timed);
        expect(
          clock?.running,
          timed,
          reason: 'The test must start with the requested timer state.',
        );

        // Packet 23 is not published by this virtual firmware bridge. Feed the
        // bridge's current logical Hall mask through the production state decoder.
        var revision =
            journey.service.latestBoardPhysicalInputState?.revision ?? 0;
        var injectedPhysicalPackets = 0;
        Future<void> reportCurrentHall(BigInt occupancy) async {
          var virtualFrame = await journey.frame();
          for (
            var attempt = 0;
            attempt < 100 &&
                BigInt.parse(virtualFrame['occupancy'] as String, radix: 16) !=
                    occupancy;
            attempt++
          ) {
            await journey.tick();
            virtualFrame = await journey.frame();
          }
          expect(
            BigInt.parse(virtualFrame['occupancy'] as String, radix: 16),
            occupancy,
            reason: 'Packet 23 must reflect the virtual board Hall snapshot.',
          );
          final body = Uint8List(BoardPhysicalInputState.bodyBytes);
          ByteData.sublistView(body)
            ..setUint64(0, occupancy.toSigned(64).toInt(), Endian.little)
            ..setUint16(8, 0, Endian.little);
          final livePackets = ble.emitted.where((packet) {
            final shared = packet.sessionPacket;
            return packet.channel == 'connection_session' &&
                packet.epoch == ble.nativeEpoch &&
                packet.pipe != null &&
                shared?.kind == ConnectionSessionKind.state;
          }).toList();
          final bridgePublishedPhysicalState = livePackets.any(
            (packet) =>
                packet.sessionPacket!.code == BoardPhysicalInputState.stateCode,
          );
          if (injectedPhysicalPackets == 0) {
            expect(
              bridgePublishedPhysicalState,
              isFalse,
              reason: 'The virtual bridge does not emit Packet 23.',
            );
          }
          final template = livePackets.lastWhere(
            (packet) =>
                packet.sessionPacket!.code == BoardPhysicalInputState.stateCode,
            orElse: () => livePackets.last,
          );
          final shared = template.sessionPacket!;
          revision = shared.sequence >= ConnectionSessionCodec.lastSequence
              ? 1
              : shared.sequence + 1;
          final packet = VirtualPacket(
            template.channel,
            ConnectionSessionCodec.encode(
              ConnectionSessionPacket(
                kind: ConnectionSessionKind.state,
                code: BoardPhysicalInputState.stateCode,
                token: shared.token,
                sequence: revision,
                body: body,
              ),
            ),
            template.epoch,
            template.pipe,
          );
          ble.emitted.add(packet);
          ble.deliver(packet);
          injectedPhysicalPackets++;
          await tester.pump();
          expect(
            BigInt.from(
              journey.service.latestBoardPhysicalInputState!.occupancyMask,
            ).toUnsigned(64),
            occupancy,
          );
        }

        await reportCurrentHall(target);
        await tester.pumpWidget(
          GameResumeScope(
            controller: resume,
            bleService: journey.service,
            child: MaterialApp(
              home: LitchMainScaffold(
                bleService: journey.service,
                boardId: _boardId,
                boards: const [],
                onDisconnect: journey.service.disconnect,
                craftController: journey.controller,
                craftLibrary: journey.library,
                initialPageIndex: 1,
                loadAppConsolePreference: () async => false,
                firmwarePageBuilder: (_, _, _, _, _) => const SizedBox.shrink(),
              ),
            ),
          ),
        );

        Future<void> tapTab(String destination) async {
          final button = find.byKey(ValueKey('main-destination-$destination'));
          await journey.until(() => button.evaluate().isNotEmpty);
          await tester.tap(button);
          await tester.pump();
        }

        final prompt = find.byKey(
          const ValueKey('craft-occupied-board-dialog'),
        );
        final appOnly = find.byKey(const ValueKey('craft-use-app-only'));
        final backToPlay = find.byKey(
          const ValueKey('craft-entry-return-to-play'),
        );
        var holdNextCraftReceipt = false;
        var holdEntryEvidence = false;
        var craftReceiptHeld = false;
        final heldEntryEvidence = <ConnectionSessionPacket>[];
        int? heldReceiptRequestId;
        int capturedCraftRequestId = 0;
        var heldGameRequestId = 0;
        bool isCraftActiveStatus(ConnectionSessionPacket packet) =>
            packet.kind == ConnectionSessionKind.state &&
            packet.code == LitchcraftProtocol.state &&
            packet.body.length > 4 &&
            (packet.body[4] & 0x61) == 0x21;
        bool isCraftReceipt(ConnectionSessionPacket packet, {int? requestId}) {
          if (packet.kind != ConnectionSessionKind.state ||
              packet.code != GameResumeProtocol.stateCode) {
            return false;
          }
          final state = GameResumeProtocol.decode(
            packet.body,
            connectionEpoch: ble.nativeEpoch,
            revision: packet.sequence,
          );
          final matches =
              state?.phase == GameResumePhase.craft &&
              state?.requestId != 0 &&
              (requestId == null || state?.requestId == requestId);
          if (matches) capturedCraftRequestId = state!.requestId;
          return matches;
        }

        ble.holdSessionPacket = (packet) {
          if (holdEntryEvidence &&
              packet.kind == ConnectionSessionKind.state &&
              (packet.isHomeState || isCraftActiveStatus(packet))) {
            heldEntryEvidence.add(packet);
            return true;
          }
          if (!holdNextCraftReceipt ||
              !isCraftReceipt(packet, requestId: heldReceiptRequestId)) {
            return false;
          }
          holdNextCraftReceipt = false;
          craftReceiptHeld = true;
          return true;
        };
        void expectGameAndArtwork(
          String reason, {
          bool compareClock = true,
          HomeClockStatus? expectedClock,
        }) {
          expect(
            journey.service.latestHomeState!.position.fen,
            fen,
            reason: reason,
          );
          if (compareClock) {
            final currentClock = journey.service.latestHomeState!.clockStatus;
            final baselineClock = expectedClock ?? clock;
            expect(
              currentClock?.enabled,
              baselineClock?.enabled,
              reason: reason,
            );
            expect(
              currentClock?.running,
              baselineClock?.running,
              reason: reason,
            );
            expect(currentClock?.paused, baselineClock?.paused, reason: reason);
            expect(
              currentClock?.activeSide,
              baselineClock?.activeSide,
              reason: reason,
            );
            expect(
              currentClock?.timerSetting,
              baselineClock?.timerSetting,
              reason: reason,
            );
            expect(
              currentClock?.setupState,
              baselineClock?.setupState,
              reason: reason,
            );
            expect(
              currentClock?.whiteRemainingSeconds,
              baselineClock?.whiteRemainingSeconds,
              reason: reason,
            );
            expect(
              currentClock?.blackRemainingSeconds,
              baselineClock?.blackRemainingSeconds,
              reason: reason,
            );
          }
          expect(
            sameLitchcraftDocument(
              journey.controller.documentSession.document,
              document,
            ),
            isTrue,
            reason: '$reason must leave artwork unchanged.',
          );
        }

        // First-pump availability is checked before any virtual board tick.
        final initialPromptStartMs = journey.now;
        final craftTab = find.byKey(const ValueKey('main-destination-craft'));
        await journey.until(() => craftTab.evaluate().isNotEmpty);
        holdEntryEvidence = scenario == 'timed-delayed-status';
        holdNextCraftReceipt = quickExit;
        heldReceiptRequestId = quickExit ? nextId : null;
        await tester.tap(craftTab);
        final initialPromptWriteStart = ble.sessionWrites.length;
        final initialPromptActionStart = ble.actionWrites.length;
        await tester.pump();
        final initialPromptElapsedMs = journey.now - initialPromptStartMs;
        final initialPromptWrites = ble.sessionWrites
            .skip(initialPromptWriteStart)
            .map((packet) => '${packet.kind.name}:${packet.code}')
            .toList();
        final initialPromptActions =
            ble.actionWrites.length - initialPromptActionStart;
        expect(prompt, findsOneWidget);
        expect(
          appOnly.hitTestable(),
          findsOneWidget,
          reason:
              'The occupied choice must be tappable on the first Craft frame.',
        );
        expect(
          initialPromptElapsedMs,
          lessThanOrEqualTo(50),
          reason:
              'An idle occupied prompt should not wait on virtual BLE work.',
        );
        expect(
          initialPromptWrites,
          timed
              ? anyOf(isEmpty, <String>['ordered:29'])
              : isEmpty,
          reason: timed
              ? 'Timed entry may start at most its asynchronous clock hold, but must not wait for Craft or artwork traffic.'
              : 'The untimed first prompt must issue no new board writes.',
        );
        expect(
          initialPromptActions,
          0,
          reason: 'The first prompt frame must not issue a board action.',
        );
        expect(journey.controller.boardActive, isFalse);
        expectGameAndArtwork('Initial occupied prompt', compareClock: !timed);
        expect(archiveCalls, 0);
        if (scenario == 'timed-delayed-status') {
          await journey.until(
            () =>
                resume.state.phase == GameResumePhase.craft &&
                resume.state.requestId != 0,
            budgetMs: 10000,
          );
          heldGameRequestId = resume.state.requestId;
          final heldGameEpoch = journey.service.connectionSessionToken;
          expect(resume.state.connectionEpoch, heldGameEpoch);
          expect(resume.state.reason, 0);
          await journey.until(
            () =>
                find
                    .text(
                      'The game clock could not be paused. Try again or return to Play.',
                    )
                    .evaluate()
                    .isNotEmpty,
            budgetMs: 10000,
          );
          expect(
            heldEntryEvidence.any((packet) => packet.isHomeState),
            isTrue,
            reason: 'The app-owned pause Home verification stays delayed.',
          );
          expect(journey.controller.needsTimedEntryClockProtection, isTrue);
          expect(resume.state.phase, GameResumePhase.craft);
          expect(resume.state.requestId, heldGameRequestId);
          expect(
            tester.widget<FilledButton>(appOnly).onPressed,
            isNotNull,
            reason:
                'App-only remains actionable after Home verification times out.',
          );
          await tester.tap(appOnly);
          await tester.pump();
          holdEntryEvidence = false;
          ble.releaseWhere(
            (packet) =>
                packet.sessionPacket?.isHomeState == true ||
                (packet.sessionPacket != null &&
                    isCraftActiveStatus(packet.sessionPacket!)),
          );
          await tester.pump();
          bool returned() => resume.state.confirmsCraftExit(
            requestId: heldGameRequestId,
            epoch: heldGameEpoch,
          );
          await journey.until(
            () =>
                !journey.controller.appOnlyChoiceBusy &&
                (journey.controller.appOnlyChoiceNeedsRetry || returned()),
          );
          if (!returned()) {
            expect(resume.state.phase, GameResumePhase.craft);
            expect(resume.state.requestId, heldGameRequestId);
            expect(journey.controller.needsTimedEntryClockProtection, isTrue);
            expect(journey.controller.appOnlyForCurrentVisit, isFalse);
            expect(prompt, findsOneWidget);
            await tester.tap(backToPlay);
            await journey.until(returned);
          }
          // Return acknowledges Reconcile before the saved position is
          // committed. Keep the matching placement steady through that step.
          await hall(target, 2500);
          await journey.finish(
            journey.service.requestCurrentHomeStateSnapshot(_boardId),
          );
          expect(returned(), isTrue);
          expect((await journey.frame())['litchcraft_active'], isFalse);
          final returnedClock = journey.service.latestHomeState!.clockStatus;
          expect(returnedClock?.running, isTrue);
          expect(returnedClock?.paused, isFalse);
          expectGameAndArtwork('Delayed status return', compareClock: false);
          expect(archiveCalls, 1);
          await tester.pumpWidget(const SizedBox.shrink());
          await journey.finish(journey.library.flush());
          await journey.finish(journey.service.disconnect());
          return;
        }
        final editorCanvas = find.byType(LitchcraftCanvasView);
        expect(editorCanvas, findsOneWidget);
        expect(
          editorCanvas.hitTestable(),
          findsNothing,
          reason: 'The prompt must block touches to the underlying canvas.',
        );
        final actionsBeforeBlockedTap = ble.actionWrites.length;
        await tester.tapAt(tester.getRect(editorCanvas).center);
        await tester.pump();
        expect(prompt, findsOneWidget);
        expect(
          ble.actionWrites.length,
          actionsBeforeBlockedTap,
          reason: 'A blocked canvas tap must not issue a board action.',
        );
        expectGameAndArtwork('Blocked editor tap', compareClock: !timed);

        if (quickExit) {
          await journey.until(() => craftReceiptHeld, budgetMs: 10000);
          expect(prompt, findsOneWidget);
          expect(find.text('Pausing the game clock…'), findsOneWidget);
          final actionsBeforeExit = ble.actionWrites.length;
          if (scenario == 'timed-quick-app-only') {
            await tester.tap(appOnly);
          } else {
            await tester.tap(backToPlay);
          }
          await tester.pump();
          if (scenario == 'timed-quick-app-only') {
            expect(prompt, findsOneWidget);
            final appOnlyButton = tester.widget<FilledButton>(appOnly);
            expect(
              appOnlyButton.onPressed,
              isNull,
              reason:
                  'The single app-only tap must remain in-flight while the hold is pending.',
            );
            expect(find.text('Pausing the game clock…'), findsOneWidget);
          } else {
            expect(prompt, findsNothing);
          }
          expect(ble.actionWrites.length, actionsBeforeExit);
          ble.releaseWhere(
            (packet) =>
                packet.sessionPacket != null &&
                isCraftReceipt(
                  packet.sessionPacket!,
                  requestId: heldReceiptRequestId,
                ),
          );
          bool returnedFromCraft() =>
              resume.state.confirmsCraftExit(
                requestId: capturedCraftRequestId,
                epoch: ble.nativeEpoch,
              ) ||
              (resume.state.phase == GameResumePhase.idle &&
                  resume.state.requestId == capturedCraftRequestId);
          await journey.until(() => returnedFromCraft(), budgetMs: 10000);
          await journey.until(
            () => journey.service.latestHomeState?.clockStatus?.paused == false,
            budgetMs: 5000,
          );
          if (scenario == 'timed-quick-app-only') {
            await journey.until(
              () =>
                  journey.controller.appOnlyForCurrentVisit &&
                  journey.controller.selected &&
                  !journey.controller.boardActive &&
                  prompt.evaluate().isEmpty,
              budgetMs: 5000,
            );
            expect(
              editorCanvas.hitTestable(),
              findsOneWidget,
              reason: 'App-only must leave the local canvas usable.',
            );
          } else {
            await journey.until(
              () =>
                  prompt.evaluate().isEmpty &&
                  !journey.controller.selected &&
                  !journey.controller.boardActive,
              budgetMs: 10000,
            );
          }
          await journey.finish(
            journey.service.requestCurrentHomeStateSnapshot(_boardId),
          );
          final returnedFrame = await journey.frame();
          expect(returnedFrame['litchcraft_active'], isFalse);
          expectGameAndArtwork('Quick $scenario exit', compareClock: false);
          final returnedClock = journey.service.latestHomeState!.clockStatus;
          expect(returnedClock?.running, isTrue);
          expect(returnedClock?.paused, isFalse);
          expect(archiveCalls, 1);
          await tester.pumpWidget(const SizedBox.shrink());
          await journey.finish(journey.library.flush());
          await journey.finish(journey.service.disconnect());
          return;
        }

        if (timed) {
          await journey.until(
            () =>
                resume.state.phase == GameResumePhase.craft &&
                find
                    .text('Game paused while you decide.')
                    .evaluate()
                    .isNotEmpty,
            budgetMs: 10000,
          );
          heldGameRequestId = resume.state.requestId;
          expect(heldGameRequestId, isNonZero);
        }
        final archiveCountWhilePrompted = archiveCalls;
        if (scenario == 'untimed-clear') {
          final actionsBeforeAppOnly = ble.actionWrites.length;
          await tester.tap(appOnly);
          await tester.pump();
          await journey.until(() => prompt.evaluate().isEmpty);
          expect(archiveCalls, archiveCountWhilePrompted);
          expect(ble.actionWrites.length, actionsBeforeAppOnly);
          expect((await journey.frame())['litchcraft_active'], isFalse);
          await tapTab('play');
          await journey.until(
            () =>
                !journey.controller.selected && !journey.controller.boardActive,
          );
          expectGameAndArtwork('Untimed app-only return', compareClock: true);
          expect(archiveCalls, archiveCountWhilePrompted);

          await tapTab('craft');
          await journey.until(
            () => appOnly.hitTestable().evaluate().isNotEmpty,
          );
          await tester.tap(backToPlay);
          await tester.pump();
          await journey.until(() => prompt.evaluate().isEmpty);
          await journey.until(
            () =>
                !journey.controller.selected && !journey.controller.boardActive,
          );
          expectGameAndArtwork(
            'Untimed Back to Play return',
            compareClock: true,
          );
          expect(archiveCalls, archiveCountWhilePrompted);

          await tapTab('craft');
          await journey.until(
            () => appOnly.hitTestable().evaluate().isNotEmpty,
          );
        }
        await hall(target, timed ? 30000 : 1200);
        if (timed) await hall(target, 31200);
        await journey.finish(
          journey.service.requestCurrentHomeStateSnapshot(_boardId),
        );
        final protectedClock = journey.service.latestHomeState!.clockStatus;
        expect(protectedClock?.enabled, timed);
        expect(protectedClock?.running, timed);
        expect(
          protectedClock?.paused,
          timed,
          reason: 'Only a timed game should be held while the choice is open.',
        );
        expect(archiveCountWhilePrompted, timed ? greaterThan(0) : 0);
        expect(archiveCalls, archiveCountWhilePrompted);
        expect(
          journey.service.latestHomeState!.gameStatus.isFinished,
          isFalse,
          reason: 'A held one-minute game must not expire during the prompt.',
        );
        expect(prompt, findsOneWidget);
        expect(
          editorCanvas.hitTestable(),
          findsNothing,
          reason: 'The confirmed timed hold must keep editor input blocked.',
        );
        expectGameAndArtwork('Protected occupied prompt', compareClock: !timed);

        if (timed) {
          await journey.until(
            () =>
                resume.state.phase == GameResumePhase.craft &&
                find
                    .text('Game paused while you decide.')
                    .evaluate()
                    .isNotEmpty,
            budgetMs: 10000,
          );
        }
        final archiveCountBeforeClear = archiveCalls;
        final requestBeforeEmptyBoard = resume.state.requestId;
        if (timed) {
          expect(requestBeforeEmptyBoard, heldGameRequestId);
        }
        expect(
          journey.controller.boardActive,
          timed,
          reason: timed
              ? 'The confirmed hold owns the protected Craft surface while the prompt blocks input.'
              : 'Untimed entry must remain in Play until the board is empty.',
        );
        var remaining = target;
        for (var square = 0; square < 64; square++) {
          final bit = BigInt.one << square;
          if ((remaining & bit) == BigInt.zero) continue;
          remaining &= ~bit;
          // Match the bridge's full stable Hall scan window for every lift.
          await hall(remaining, 2500);
          await reportCurrentHall(remaining);
          expectGameAndArtwork(
            'Ordered Play removal at $square',
            compareClock: remaining != BigInt.zero,
            expectedClock: timed ? protectedClock : null,
          );
          if (remaining != BigInt.zero) {
            expect(
              prompt,
              findsOneWidget,
              reason: 'The prompt must remain while occupied squares remain.',
            );
            expect(
              journey.controller.boardActive,
              timed,
              reason: timed
                  ? 'The confirmed game hold must keep the protected Craft surface active.'
                  : 'Partial removal must not admit board Craft.',
            );
            if (timed) {
              expect(
                journey.service.latestHomeState!.clockStatus?.paused,
                isTrue,
                reason: 'The held clock must stay paused during piece removal.',
              );
            }
            expect(archiveCalls, archiveCountBeforeClear);
          }
        }
        expect(remaining, BigInt.zero);
        await journey.until(
          () =>
              resume.state.phase == GameResumePhase.craft &&
              resume.state.requestId != 0 &&
              (timed
                  ? resume.state.requestId == heldGameRequestId
                  : resume.state.requestId != requestBeforeEmptyBoard) &&
              journey.controller.boardActive &&
              !journey.controller.pending &&
              !resume.busy,
          budgetMs: 30000,
        );
        expect(
          prompt,
          findsNothing,
          reason:
              'Empty-board admission should resolve without another tab tap.',
        );
        final admittedRequest = resume.state.requestId;
        expectGameAndArtwork(
          'Protected empty-board Craft admission',
          compareClock: false,
        );
        expect(
          admittedRequest,
          timed ? heldGameRequestId : isNot(requestBeforeEmptyBoard),
        );
        expect(resume.state.suspended, isTrue);
        expect(
          archiveCalls,
          archiveCountBeforeClear + (timed ? 0 : 1),
          reason: timed
              ? 'The confirmed timed hold must carry through empty admission without a second archive.'
              : 'The untimed empty-board path should archive its replacement once.',
        );

        await tester.pump();
        expect(prompt, findsNothing);
        await tapTab('play');
        await journey.until(
          () =>
              resume.state.phase == GameResumePhase.reconcile &&
              !journey.controller.selected &&
              !journey.controller.boardActive,
          budgetMs: 10000,
        );
        final returnedBoard =
            (await ble.command(tester, {
                  'op': 'frame',
                }, flushOperations: false))['frame']
                as Map<String, dynamic>;
        final playVisible = find
            .byType(HomeChessboard)
            .hitTestable()
            .evaluate()
            .isNotEmpty;
        expect(
          returnedBoard['litchcraft_active'],
          isFalse,
          reason: 'The explicit Play return must leave native Craft inactive.',
        );
        final returnedFen = journey.service.latestHomeState!.position.fen;
        final returnedArtworkMatches = sameLitchcraftDocument(
          journey.controller.documentSession.document,
          document,
        );
        final returnedRequest = resume.state.requestId;
        final returnedSuspended = resume.state.suspended;
        await journey.finish(resume.waitUntilIdle());
        if (archiveWork.isNotEmpty) {
          await journey.finish(Future.wait(archiveWork));
        }
        await journey.finish(ingestion.idle);
        await tester.pumpWidget(const SizedBox.shrink());
        await journey.finish(journey.library.flush());
        await journey.finish(journey.service.disconnect());
        expect(
          playVisible,
          isTrue,
          reason: 'The explicit Play tab should be visible after Craft exit.',
        );
        expect(
          returnedFen,
          fen,
          reason: 'Play return must preserve the held game position.',
        );
        expect(
          returnedArtworkMatches,
          isTrue,
          reason: 'Play return must preserve the held artwork.',
        );
        expect(returnedRequest, admittedRequest);
        expect(returnedSuspended, isFalse);
      },
      skip: Platform.environment['LITCH_VIRTUAL_BRIDGE'] == null,
    );
  }

  for (final choice in ['discard', 'keep', 'dismiss', 'large text back']) {
    testWidgets('cleared ongoing game Craft entry: $choice', (tester) async {
      final native = (await tester.runAsync(
        () => VirtualLitchProcess.start(1, false, hardwareV3: true),
      ))!;
      final ble = VirtualLitchGattBle(native, negotiatedMtu: 247);
      final journey = _Journey(tester, ble);
      if (choice == 'large text back') {
        tester.view.physicalSize = const Size(844, 390);
      }
      addTearDown(() async {
        await journey.settle(expectStoreBatches: false);
        await journey.dispose();
      });
      await journey.connect();
      final opening = BigInt.parse('ffff00000000ffff', radix: 16);
      Future<void> hall(BigInt occupancy, int ms) async {
        await ble.command(tester, {
          'op': 'hall',
          'mask': occupancy.toRadixString(16).padLeft(16, '0'),
        }, flushOperations: false);
        await ble.advance(tester, ms);
      }

      await hall(opening, 1000);
      await hall(opening & ~(BigInt.one << 52), 300);
      await hall((opening & ~(BigInt.one << 52)) | (BigInt.one << 36), 2500);
      await journey.until(
        () =>
            journey.service.latestHomeState?.position.sideToMove.name ==
            'black',
      );
      final gameFen = journey.service.latestHomeState!.position.fen;
      await hall(BigInt.zero, 500);
      await journey.until(
        () =>
            journey.service.latestHomeState?.physicalStatus.occupiedSquares ==
            BigInt.zero,
      );
      debugPrint(
        'GAME_ENTRY played e2→e4 through Hall, cleared all pieces; game="$gameFen" next=choose board discard or local app',
      );
      await tester.pumpWidget(
        MaterialApp(
          builder: (context, child) => MediaQuery(
            data: MediaQuery.of(context).copyWith(
              textScaler: TextScaler.linear(
                choice == 'large text back' ? 2 : 1,
              ),
            ),
            child: child!,
          ),
          home: Scaffold(
            body: LitchcraftScreen(
              controller: journey.controller,
              library: journey.library,
            ),
          ),
        ),
      );
      final from = ble.writes.length;
      await journey.finish(journey.controller.enter());
      await tester.pump();
      await tester.pump(const Duration(milliseconds: 300));
      expect(
        find.byKey(const ValueKey('craft-game-entry-choice')),
        findsOneWidget,
      );
      expect(
        find.byKey(const ValueKey('craft-game-entry-cancel')),
        findsNothing,
      );
      if (choice == 'large text back') {
        await tester.binding.handlePopRoute();
      } else if (choice == 'dismiss') {
        await tester.tapAt(const Offset(4, 4));
      } else {
        await tester.tap(find.byKey(ValueKey('craft-game-entry-$choice')));
      }
      await tester.pump();
      await journey.until(
        () => find
            .byKey(const ValueKey('craft-game-entry-choice'))
            .evaluate()
            .isEmpty,
      );
      if (choice == 'discard') {
        await journey.until(() => journey.controller.boardActive);
        await journey.mode(true);
        expect(journey.service.latestHomeState!.freshSetup, isTrue);
        expect(
          journey.service.latestHomeState!.physicalStatus.occupiedSquares,
          BigInt.zero,
        );
      } else {
        await journey.boardMode(false);
        expect(journey.service.latestHomeState!.position.fen, gameFen);
        expect(journey.controller.boardActive, isFalse);
        if (choice == 'keep') {
          await journey.finish(journey.service.disconnect());
          await journey.finish(journey.service.connect(_boardId));
          await journey.finish(journey.service.openConnectionSession(_boardId));
          await journey.finish(journey.controller.revalidateSelectedBoard());
          await journey.until(() => !ble.hasPendingOperations);
          final canvas = tester.getRect(find.byType(LitchcraftCanvasView));
          await tester.tapAt(canvas.center);
          await tester.pump();
          expect(journey.controller.hasMarks, isTrue);
          await tester.tap(find.byKey(const ValueKey('craft-animate')));
          await tester.pump(const Duration(milliseconds: 300));
          await tester.tap(find.byKey(const ValueKey('craft-add-frame')));
          await tester.pump();
          await tester.tap(find.byKey(const ValueKey('craft-preview')));
          await tester.pump(const Duration(milliseconds: 300));
          expect(
            find.byKey(const ValueKey('craft-animation-playing-indicator')),
            findsOneWidget,
          );
          expect(journey.controller.animationPlaying, isFalse);
          await tester.tap(find.byKey(const ValueKey('craft-preview')));
          await tester.pump();
        }
      }
      final sharedWrites = ble.writes
          .skip(from)
          .where((w) => w['channel'] == 'connection_session')
          .map(
            (w) => ConnectionSessionCodec.decode(
              Uint8List.fromList(w['bytes'] as List<int>),
            ),
          )
          .whereType<ConnectionSessionPacket>()
          .toList();
      final ordered = sharedWrites.where(
        (p) => p.kind == ConnectionSessionKind.ordered,
      );
      final resets = ordered.where(
        (p) =>
            p.code == LitchControlProtocol.connectionActionOpcode &&
            p.body[1] == 3,
      );
      expect(resets, hasLength(choice == 'discard' ? 1 : 0));
      final assembler = ConnectionLitchcraftAssembler();
      final modeRequests = <Uint8List>[];
      for (final packet in sharedWrites) {
        final domain =
            packet.kind == ConnectionSessionKind.ordered &&
                packet.code == ConnectionSession.litchcraftModeOpcode
            ? packet.body
            : packet.kind == ConnectionSessionKind.object &&
                  packet.code == ConnectionLitchcraftCodec.objectOpcode
            ? assembler.accept(packet.body)
            : null;
        if (domain != null &&
            domain.length == 8 &&
            domain[0] == LitchcraftProtocol.magic &&
            domain[1] == LitchcraftProtocol.enter) {
          modeRequests.add(domain);
        }
      }
      expect(modeRequests, hasLength(choice == 'discard' ? 1 : 0));
      journey.checkpoint('ongoing game choice=$choice', await journey.frame());
      await journey.settle(expectStoreBatches: false);
    });
  }

  for (final mtu in [23, 247]) {
    testWidgets(
      'modern Store Tool and Exit preempt upload at MTU $mtu',
      (tester) async {
        final native = (await tester.runAsync(
          () => VirtualLitchProcess.start(1, false, hardwareV3: true),
        ))!;
        final ble = VirtualLitchGattBle(
          native,
          negotiatedMtu: mtu,
          operationIntervalMs: 20,
        );
        final journey = _Journey(tester, ble);
        addTearDown(journey.dispose);
        await journey.connect();
        await journey.seed(frames: 8);
        final controller = journey.controller;

        var uploadCompleted = true;
        Future<void> upload(int square) async {
          final source = LitchcraftDocumentSession(
            controller.documentSession.document,
          )..paintSelectedFrame(squares: [square], mask: 15, color: 0xabcdef);
          uploadCompleted = false;
          final work = controller.replaceDocument(source.document);
          work.then<void>(
            (_) => uploadCompleted = true,
            onError: (Object _, StackTrace _) => uploadCompleted = true,
          );
          source.dispose();
          work.ignore();
          await journey.until(() => ble.pendingExactBatches > 0);
          expect(
            uploadCompleted,
            isFalse,
            reason: 'The oracle must observe outstanding artwork work',
          );
        }

        Future<void> measureTool(
          String label,
          bool erase, {
          bool duringBatch = false,
        }) async {
          final singleWritesBefore = ble.singleWrites.length;
          if (duringBatch) expect(ble.pendingExactBatches, greaterThan(0));
          final start = journey.now;
          final work = controller.setBrush(eraser: erase);
          expect(
            controller.eraser,
            erase,
            reason: 'Tool feedback is immediate',
          );
          work.ignore();
          if (duringBatch) {
            await journey.until(
              () => ble.singleWrites.skip(singleWritesBefore).any((write) {
                final packet = ConnectionSessionCodec.decode(
                  Uint8List.fromList(write.value),
                );
                return write.batchPending &&
                    !write.withResponse &&
                    packet?.kind == ConnectionSessionKind.ordered &&
                    packet?.code == ConnectionSession.litchcraftToolOpcode;
              }),
            );
            expect(
              uploadCompleted,
              isFalse,
              reason:
                  'Interactive admission cannot wait for the whole transfer',
            );
          }
          var board = await journey.frame();
          while (board['litchcraft_erasing'] != erase &&
              journey.now - start < 1000) {
            await journey.tick();
            board = await journey.frame();
          }
          final acceptedMs = journey.now - start;
          expect(board['litchcraft_erasing'], erase);
          await journey.finish(work);
          debugPrint(
            'SIMULATED_DIAGNOSTIC epoch=4 mtu=$mtu action=$label '
            'receiver_ms=$acceptedMs terminal_ms=${journey.now - start}',
          );
        }

        await upload(7);
        await measureTool('erase-during-upload', true, duringBatch: true);
        final olderTool = ble.emitted.lastWhere((packet) {
          if (packet.channel != 'connection_session') return false;
          final shared = ConnectionSessionCodec.decode(
            Uint8List.fromList(packet.bytes),
          );
          return shared?.kind == ConnectionSessionKind.state &&
              shared?.code == ConnectionSession.litchcraftStateCode;
        });
        await measureTool('paint-during-upload', false);
        ble.deliver(olderTool);
        await tester.pump();
        expect(
          controller.eraser,
          isFalse,
          reason: 'Old shared Tool State cannot rewind the latest selection',
        );
        await journey.until(
          () => !controller.pending && !ble.hasPendingOperations,
        );

        // A physical O tap is Redo; Paint/Erase belongs to its one-second hold.
        // Do not drain SDK work while down: its per-operation clock advances
        // can turn a nominal 30ms press into a hold at the minimum MTU.
        final tapStarted = (await journey.frame())['now_ms'] as int;
        for (final down in [true, false]) {
          await ble.command(tester, {
            'op': 'button',
            'owner': 1,
            'button': 6,
            'down': down,
          }, flushOperations: false);
          await ble.command(tester, {
            'op': 'advance',
            'ms': 30,
          }, flushOperations: false);
        }
        final tapElapsed =
            ((await journey.frame())['now_ms'] as int) - tapStarted;
        expect(
          tapElapsed,
          60,
          reason: 'Both raw edges receive the real 20ms debounce',
        );
        await ble.flush(tester);
        await ble.advance(tester, 800);
        expect(controller.eraser, isFalse);
        expect((await journey.frame())['litchcraft_erasing'], isFalse);
        journey.checkpoint('physical-O-tap-keeps-Paint', await journey.frame());
        await journey.button(6, true);
        await ble.advance(tester, 1000);
        await journey.until(() => controller.eraser);
        expect((await journey.frame())['litchcraft_erasing'], isTrue);
        await journey.button(6, false);
        await ble.advance(tester, 800);
        expect(
          controller.eraser,
          isTrue,
          reason: 'Release preserves the hold-selected Erase tool',
        );
        journey.checkpoint(
          'physical-O-hold-selects-Erase',
          await journey.frame(),
        );
        await journey.finish(controller.setBrush(eraser: false));

        await upload(8);
        final draft = controller.documentSession.document;
        final leaving = controller.leave();
        leaving.ignore();
        final start = journey.now;
        await journey.boardMode(false);
        final exitReceiverMs = journey.now - start;
        debugPrint(
          'SIMULATED_DIAGNOSTIC epoch=4 mtu=$mtu action=exit-during-upload receiver_ms=$exitReceiverMs',
        );
        await journey.finish(leaving);
        ble.deliver(olderTool);
        await tester.pump();
        expect(
          controller.boardActive,
          isFalse,
          reason: 'Old mode State cannot reverse departure',
        );
        expect(
          sameLitchcraftDocument(controller.documentSession.document, draft),
          isTrue,
        );
        final reenterStart = journey.now;
        final entering = controller.enter();
        entering.ignore();
        await journey.boardMode(true);
        final enterReceiverMs = journey.now - reenterStart;
        debugPrint(
          'SIMULATED_DIAGNOSTIC epoch=4 mtu=$mtu action=reenter receiver_ms=$enterReceiverMs',
        );
        await journey.finish(entering);
        await journey.mode(true);
        expect(
          sameLitchcraftDocument(controller.documentSession.document, draft),
          isTrue,
        );
        expect(
          controller.status,
          LitchcraftStatus.conflict,
          reason:
              'Exit interrupted a replacement before adoption; the draft needs its existing explicit source recovery',
        );
        await journey.finish(controller.resolveConflict(useBoard: false));
        await journey.until(
          () => !controller.pending && !controller.boardArtworkUnresolved,
        );
        await journey.paintAfterReturn();
        journey.checkpoint('upload-exit-return-mtu$mtu', await journey.frame());
        await journey.settle();
        // Physical acceptance remains <50 ms on the current app/board pair.
        // This sequential SDK pipe does not model native queue/radio timing.
        debugPrint(
          'PHYSICAL_GATE pending: Tool/Enter/Exit receiver start <50ms; '
          'native Android/Swift admission suites cover batch/control scheduling',
        );
      },
      variant: TargetPlatformVariant.only(TargetPlatform.android),
      skip: Platform.environment['LITCH_VIRTUAL_BRIDGE'] == null,
    );
  }

  testWidgets(
    'modern Store occupied refusal, retry and physical mode following',
    (tester) async {
      final native = (await tester.runAsync(
        () => VirtualLitchProcess.start(1, false, hardwareV3: true),
      ))!;
      final ble = VirtualLitchGattBle(native, operationIntervalMs: 20);
      final journey = _Journey(tester, ble);
      addTearDown(journey.dispose);
      await journey.connect();
      await ble.command(tester, {'op': 'hall', 'mask': '0000000000000001'});
      final draft = journey.controller.documentSession.document;
      await journey.finish(journey.controller.enter());
      await journey.mode(false);
      expect(journey.controller.status, LitchcraftStatus.boardNotEmpty);
      expect(
        sameLitchcraftDocument(
          journey.controller.documentSession.document,
          draft,
        ),
        isTrue,
      );
      expect((await journey.frame())['occupancy'], '0000000000000001');
      await ble.command(tester, {'op': 'hall', 'mask': '0000000000000000'});
      await ble.advance(tester, 1000);
      await journey.seed();
      await journey.finish(
        journey.controller.setBrush(color: 0xff7430, targetMask: 15),
      );
      await journey.finish(journey.controller.leave());
      await journey.mode(false);
      expect(journey.controller.selected, isFalse);
      expect(
        sameLitchcraftDocument(
          journey.controller.documentSession.document,
          draft,
        ),
        isFalse,
        reason: 'The explicit two-frame seed replaces only the fixture blank',
      );
      final saved = journey.controller.documentSession.document;
      var resolved = false;
      final pages = <int>[];
      await tester.pumpWidget(
        MaterialApp(
          home: LitchMainScaffold(
            bleService: journey.service,
            boardId: _boardId,
            boards: const [],
            onDisconnect: journey.service.disconnect,
            craftController: journey.controller,
            craftLibrary: journey.library,
            initialPageIndex: 1,
            onModeResolved: () => resolved = true,
            onPageSelected: pages.add,
            loadAppConsolePreference: () async => false,
            firmwarePageBuilder: (_, _, _, _, _) => const SizedBox.shrink(),
          ),
        ),
      );
      await journey.until(
        () => resolved && find.byType(NavigationBar).evaluate().isNotEmpty,
      );
      expect(
        tester.widget<NavigationBar>(find.byType(NavigationBar)).selectedIndex,
        0,
      );
      final emittedBefore = ble.emitted.length;
      await journey.chord();
      await journey.boardMode(true);
      final modePackets = _modePackets(ble.emitted.skip(emittedBefore));
      debugPrint(
        'PHYSICAL_MODE entry raw=${modePackets.where((p) => p.requestId == 0).map((p) => {'event': p.event, 'session': p.session, 'revision': p.revision, 'payload': p.payload}).toList()}',
      );
      expect(
        modePackets.any((p) => p.requestId == 0 && p.payload[1] & 1 != 0),
        isTrue,
      );
      await journey.mode(true);
      await journey.until(
        () => journey.controller.selected && !journey.controller.pending,
      );
      expect(
        sameLitchcraftDocument(
          journey.controller.documentSession.document,
          saved,
        ),
        isTrue,
      );
      await journey.until(() => pages.contains(0));
      expect(
        tester.widget<NavigationBar>(find.byType(NavigationBar)).selectedIndex,
        1,
      );
      journey.checkpoint('physical-entry-followed', await journey.frame());
      await journey.paintAfterReturn(alreadyMounted: true);
      final painted = journey.controller.documentSession.document;
      await journey.chord();
      await journey.mode(false);
      await journey.until(() => pages.last == 1);
      expect(
        tester.widget<NavigationBar>(find.byType(NavigationBar)).selectedIndex,
        0,
      );
      expect(
        sameLitchcraftDocument(
          journey.controller.documentSession.document,
          painted,
        ),
        isTrue,
      );
      journey.checkpoint('physical-exit-followed', await journey.frame());

      // A real completed move establishes the game exception. Occupancy alone
      // is not evidence of an in-progress game, and Craft brush pieces must
      // still permit the ordinary Exit paths above.
      final mapping = ((await journey.frame())['logical_to_physical'] as List)
          .cast<int>();
      Future<void> hall(BigInt logical) => ble.command(tester, {
        'op': 'hall',
        'mask': List.generate(64, (square) => square)
            .where(
              (square) => (logical & (BigInt.one << square)) != BigInt.zero,
            )
            .fold<BigInt>(
              BigInt.zero,
              (physical, square) => physical | (BigInt.one << mapping[square]),
            )
            .toRadixString(16)
            .padLeft(16, '0'),
      });
      final opening = BigInt.parse('FFFF00000000FFFF', radix: 16);
      await hall(opening);
      await ble.advance(tester, 2500);
      final lifted = opening & ~(BigInt.one << 52); // e2.
      await hall(lifted);
      await ble.advance(tester, 30);
      await hall(lifted | (BigInt.one << 36)); // e4.
      await ble.advance(tester, 2550);
      await journey.finish(
        journey.service.requestCurrentHomeStateSnapshot(_boardId),
      );
      await journey.until(
        () =>
            journey.service.latestHomeState?.position.fen.contains(
              '4P3/8/PPPP1PPP/RNBQKBNR b',
            ) ==
            true,
      );
      final gameFen = journey.service.latestHomeState!.position.fen;
      final playBoard = find.byType(HomeChessboard);
      await journey.until(
        () =>
            playBoard.evaluate().isNotEmpty &&
            tester.widget<HomeChessboard>(playBoard).snapshot.position?.fen ==
                gameFen,
      );
      final position = tester
          .widget<HomeChessboard>(playBoard)
          .snapshot
          .position!;
      expect(position.pieces[52], isNull, reason: 'Play shows e2 empty');
      expect(
        position.pieces[36],
        'P',
        reason: 'Play shows the white pawn on e4',
      );
      expect(position.sideToMove, HomeSide.black);
      final gameFrame = await journey.frame();
      final gameStore = await journey.store();
      Future<void> keepGameForLocalArtwork() async {
        final keep = find.byKey(const ValueKey('craft-game-entry-keep'));
        await journey.until(() => keep.evaluate().isNotEmpty);
        await tester.tap(keep);
        await journey.until(
          () => find
              .byKey(const ValueKey('craft-game-entry-choice'))
              .evaluate()
              .isEmpty,
        );
        await tester.pump(const Duration(milliseconds: 300));
      }

      await tester.tap(find.byKey(const ValueKey('main-destination-craft')));
      await journey.until(
        () =>
            !journey.controller.pending &&
            journey.controller.status != LitchcraftStatus.connecting,
      );
      expect(
        journey.controller.status,
        LitchcraftStatus.gameActive,
        reason: journey.controller.errorMessage,
      );
      final occupiedRefusal = await journey.frame();
      expect(occupiedRefusal['litchcraft_active'], isFalse);
      expect(occupiedRefusal['occupancy'], gameFrame['occupancy']);
      expect(journey.service.latestHomeState!.position.fen, gameFen);
      await keepGameForLocalArtwork();
      // Clearing the Hall sensors cannot make an ongoing game eligible for
      // ordinary Craft admission.
      await hall(BigInt.zero);
      expect((await journey.frame())['litchcraft_active'], isFalse);
      await tester.tap(find.byKey(const ValueKey('main-destination-play')));
      await journey.until(() => !journey.controller.selected);
      await tester.tap(find.byKey(const ValueKey('main-destination-craft')));
      await journey.until(
        () => journey.controller.status == LitchcraftStatus.gameActive,
      );
      expect(
        find.text(
          'Your game stays on the board. Finish it in Play to paint live.',
        ),
        findsOneWidget,
      );
      expect(find.textContaining('Board controls unavailable'), findsNothing);
      final refused = await journey.frame();
      expect(refused['litchcraft_active'], isFalse);
      expect(refused['occupancy'], '0000000000000000');
      expect(refused['litchcraft_session'], gameFrame['litchcraft_session']);
      expect(refused['litchcraft_revision'], gameFrame['litchcraft_revision']);
      expect(
        (await journey.store())['root_generation'],
        gameStore['root_generation'],
      );
      expect(
        sameLitchcraftDocument(
          journey.controller.documentSession.document,
          painted,
        ),
        isTrue,
      );
      await keepGameForLocalArtwork();
      await tester.tap(find.byKey(const ValueKey('main-destination-play')));
      await journey.until(
        () =>
            !journey.controller.selected &&
            tester
                    .widget<NavigationBar>(find.byType(NavigationBar))
                    .selectedIndex ==
                0,
      );
      await journey.finish(
        journey.service.requestCurrentHomeStateSnapshot(_boardId),
      );
      expect(journey.service.latestHomeState!.position.fen, gameFen);
      journey.checkpoint('active-game-refused-and-returned-to-Play', refused);
      await journey.settle();
    },
    variant: TargetPlatformVariant({
      TargetPlatform.android,
      TargetPlatform.iOS,
    }),
    skip: Platform.environment['LITCH_VIRTUAL_BRIDGE'] == null,
  );

  for (final action in ['add', 'delete']) {
    testWidgets(
      'modern Store pending $action departs and reenters without late replay',
      (tester) async {
        final native = (await tester.runAsync(
          () => VirtualLitchProcess.start(1, false, hardwareV3: true),
        ))!;
        final ble = VirtualLitchGattBle(native, operationIntervalMs: 20);
        final journey = _Journey(tester, ble);
        addTearDown(journey.dispose);
        await journey.connect();
        await journey.seed();
        await journey.finish(
          journey.controller.setBrush(color: 0xff7430, targetMask: 15),
        );
        await ble.command(tester, {'op': 'store_worker', 'enabled': false});
        final before = await journey.store();
        final writesBefore = ble.writes.length;
        final prior = journey.controller.documentSession.document;
        final edit = action == 'add'
            ? journey.controller.addAnimationFrame()
            : journey.controller.deleteAnimationFrame();
        bool? accepted;
        final terminal = edit.then<Object?>((value) {
          accepted = value;
          return null;
        }, onError: (Object error, StackTrace _) => error);
        // Both source/neighbor frames are cached in this seed. Layout accepts
        // in live RAM; the paused worker holds its separate durable publication.
        await journey.finish(terminal);
        final held = await journey.store();
        expect(before['dirty'], isFalse);
        expect(accepted, isTrue);
        expect(held['dirty'], isTrue);
        expect(held['live_revision'], (before['live_revision'] as int) + 1);
        expect(
          journey.controller.documentSession.document.frames.length,
          prior.frames.length + (action == 'add' ? 1 : -1),
        );
        Set<String> frameEdits() => ble.writes
            .skip(writesBefore)
            .where((write) => write['channel'] == 'connection_session')
            .map(
              (write) => ConnectionSessionCodec.decode(
                Uint8List.fromList(write['bytes'] as List<int>),
              ),
            )
            .whereType<ConnectionSessionPacket>()
            .where(
              (packet) =>
                  packet.kind == ConnectionSessionKind.ordered &&
                  packet.code ==
                      ConnectionSession.litchcraftStoreFrameEditOpcode,
            )
            .map((packet) => '${packet.token}:${packet.sequence}')
            .toSet();
        final originalEdit = frameEdits();
        expect(originalEdit, hasLength(1));
        expect(held['root_generation'], before['root_generation']);
        expect(held['frame_count'], before['frame_count']);
        debugPrint(
          'MODE_ORDER $action held live_revision=${held['live_revision']} '
          'dirty=${held['dirty']} durable_frames=${held['frame_count']} '
          'root=${held['root_generation']} next=Exit with save worker paused',
        );
        final intended = journey.controller.documentSession.document;
        expect(sameLitchcraftDocument(intended, prior), isFalse);
        await journey.finish(journey.controller.leave());
        await journey.mode(false);
        expect(
          sameLitchcraftDocument(
            journey.controller.documentSession.document,
            intended,
          ),
          isTrue,
        );
        await ble.command(tester, {'op': 'store_worker', 'enabled': true});
        Object? completion;
        await journey.finish(terminal.then((value) => completion = value));
        expect(
          completion,
          isNull,
          reason: 'An accepted live edit survives departure',
        );
        await ble.advance(tester, 500);
        final published = await journey.store();
        expect(published['structural_pending'], isFalse);
        expect(published['dirty'], isFalse);
        expect(published['frame_count'], intended.frames.length);
        expect(
          published['root_generation'],
          (before['root_generation'] as int) + 1,
          reason: 'The accepted layout publishes exactly once after departure',
        );
        debugPrint(
          'MODE_ORDER $action departed dirty=${published['dirty']} '
          'durable_frames=${published['frame_count']} '
          'root=${published['root_generation']} next=reenter without replay',
        );
        expect((await journey.frame())['litchcraft_active'], isFalse);
        await journey.finish(journey.controller.enter());
        await journey.mode(true);
        await journey.until(
          () => !journey.controller.pending && !ble.hasPendingOperations,
        );
        expect(
          sameLitchcraftDocument(
            journey.controller.documentSession.document,
            intended,
          ),
          isTrue,
        );
        expect(journey.controller.status, LitchcraftStatus.live);
        expect(
          (await journey.store())['root_generation'],
          published['root_generation'],
          reason: 'Reentry does not republish the already accepted layout',
        );
        await journey.until(
          () =>
              !journey.controller.pending &&
              !journey.controller.boardArtworkUnresolved,
        );
        expect(
          sameLitchcraftDocument(
            journey.controller.documentSession.document,
            intended,
          ),
          isTrue,
        );
        await journey.paintAfterReturn();
        expect(
          frameEdits(),
          originalEdit,
          reason:
              'Returning may not repeat an accepted layout edit under a new identity',
        );
        journey.checkpoint('$action-depart-return', await journey.frame());
        await journey.settle();
      },
      variant: TargetPlatformVariant({
        TargetPlatform.android,
        TargetPlatform.iOS,
      }),
      skip: Platform.environment['LITCH_VIRTUAL_BRIDGE'] == null,
    );
  }

  for (final mate in [true, false]) {
    testWidgets(
      'Play shows ${mate ? "Fool’s Mate" : "a threefold draw"} and reopens the game after Undo',
      (tester) async {
        final native = (await tester.runAsync(
          () => VirtualLitchProcess.start(1, false, hardwareV3: true),
        ))!;
        final ble = VirtualLitchGattBle(native, operationIntervalMs: 20);
        final journey = _Journey(tester, ble);
        addTearDown(journey.dispose);
        await journey.connect();
        await tester.pumpWidget(
          MaterialApp(
            home: LitchMainScaffold(
              bleService: journey.service,
              boardId: _boardId,
              boards: const [],
              onDisconnect: journey.service.disconnect,
              craftController: journey.controller,
              craftLibrary: journey.library,
              loadAppConsolePreference: () async => false,
              firmwarePageBuilder: (_, _, _, _, _) => const SizedBox.shrink(),
            ),
          ),
        );
        final playBoard = find.byType(HomeChessboard);
        final mapping = ((await journey.frame())['logical_to_physical'] as List)
            .cast<int>();
        var occupancy = BigInt.parse('ffff00000000ffff', radix: 16);
        Future<void> observe(int delayMs) async {
          var physical = BigInt.zero;
          for (var square = 0; square < 64; square++) {
            if ((occupancy & (BigInt.one << square)) != BigInt.zero) {
              physical |= BigInt.one << mapping[square];
            }
          }
          await ble.command(tester, {
            'op': 'hall',
            'mask': physical.toRadixString(16).padLeft(16, '0'),
          });
          await ble.advance(tester, delayMs);
        }

        Future<void> move(int from, int to) async {
          occupancy &= ~(BigInt.one << from);
          await observe(40);
          occupancy |= BigInt.one << to;
          await observe(2200);
        }

        await observe(2500);
        await journey.until(() => playBoard.evaluate().isNotEmpty);
        final page = Scrollable.of(
          tester.element(playBoard),
          axis: Axis.vertical,
        );
        // f3 e5 g4 Qh4#, or two repetitions of Nf3 Nf6 Ng1 Ng8.
        const knightCycle = [(62, 45), (6, 21), (45, 62), (21, 6)];
        final moves = mate
            ? [(53, 45), (12, 28), (54, 38), (3, 39)]
            : [...knightCycle, ...knightCycle];
        for (final (index, (from, to)) in moves.indexed) {
          await move(from, to);
          if (index == 1) {
            await journey.until(
              () => find.text('Classic · Move 2').evaluate().isNotEmpty,
            );
          }
        }
        await journey.finish(
          journey.service.requestCurrentHomeStateSnapshot(_boardId),
        );
        HomeBoardSnapshot onPlay() =>
            tester.widget<HomeChessboard>(playBoard).snapshot;
        await journey.until(() => onPlay().gameStatus?.isFinished == true);
        final result = onPlay().gameStatus!;
        expect(result.outcome, mate ? 'checkmate' : 'draw');
        expect(result.winner, mate ? 'black' : 'none');
        expect(find.text(mate ? 'P2 wins' : 'Draw'), findsOneWidget);
        final finalMoveNumber = mate ? 3 : 5;
        expect(onPlay().position?.fullmoveNumber, finalMoveNumber);

        final undo = find.byKey(const ValueKey('control:undo'));
        await tester.ensureVisible(undo);
        await tester.pumpAndSettle();
        await tester.tap(undo);
        await journey.until(
          () => journey.service.latestHomeState?.undoPending == true,
        );
        await move(moves.last.$2, moves.last.$1);
        await journey.finish(
          journey.service.requestCurrentHomeStateSnapshot(_boardId),
        );
        page.position.jumpTo(page.position.minScrollExtent);
        await tester.pump();
        await journey.until(
          () =>
              onPlay().gameStatus?.isFinished == false &&
              onPlay().physicalPositionMatches == true &&
              find.text('P2 to move').evaluate().isNotEmpty,
        );
        expect(onPlay().position?.sideToMove, HomeSide.black);
        expect(find.text('P2 to move'), findsOneWidget);
        expect(onPlay().position?.fullmoveNumber, finalMoveNumber - 1);
        expect(
          find.text('Classic · Move ${finalMoveNumber - 1}'),
          findsOneWidget,
        );
        await journey.settle();
      },
      variant: TargetPlatformVariant({
        TargetPlatform.android,
        TargetPlatform.iOS,
      }),
      skip: Platform.environment['LITCH_VIRTUAL_BRIDGE'] == null,
    );
  }
}
