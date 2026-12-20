import 'dart:io';

import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:litch_mobile/src/models/game_archive.dart';
import 'package:litch_mobile/src/models/home_board_snapshot.dart';
import 'package:litch_mobile/src/models/post_game_review.dart';
import 'package:litch_mobile/src/models/settings_state_wire_codec.dart';
import 'package:litch_mobile/src/screens/game_library_screen.dart';
import 'package:litch_mobile/src/screens/post_game_review_screen.dart';
import 'package:litch_mobile/src/services/connection_game_history_codec.dart';
import 'package:litch_mobile/src/services/connection_session_codec.dart';
import 'package:litch_mobile/src/services/current_game_sync_protocol.dart';
import 'package:litch_mobile/src/services/game_history_protocol.dart';
import 'package:litch_mobile/src/services/game_library_repository.dart';
import 'package:litch_mobile/src/services/game_library_store.dart';
import 'package:litch_mobile/src/services/physical_game_history_ingestion.dart';
import 'package:litch_mobile/src/widgets/game_history_view_scope.dart';
import 'package:shared_preferences/shared_preferences.dart';

import 'virtual_litch/native_process.dart';
import 'virtual_litch/sdk_ble.dart';

void main() {
  for (final openFirst in [false, true]) {
    testWidgets(
      'Games recovers an unannounced CPU move, already reviewing = $openFirst',
      (tester) async {
        SharedPreferences.setMockInitialValues({});
        final dir = (await tester.runAsync(
          () => Directory.systemTemp.createTemp('litch-current-game-'),
        ))!;
        final store = GameLibraryStore(Directory('${dir.path}/library'));
        final repo = GameLibraryRepository(store);
        final native = (await tester.runAsync(
          () => VirtualLitchProcess.start(
            2,
            true,
            hardwareV3: true,
            liveHistory: true,
            secondPlayerCpu: true,
          ),
        ))!;
        final ble = VirtualLitchGattBle(native, negotiatedMtu: 247);
        final service = ble.createService();
        final owner = PhysicalGameHistoryIngestion(
          bleService: service,
          repository: repo,
          receiveDirectory: Directory('${dir.path}/receive'),
        );
        const deviceId = 'virtual-litch-production';
        var occupied = BigInt.parse('ffff00000000ffff', radix: 16);
        Future<void> hall(int settleMs) async {
          await ble.command(tester, {
            'op': 'hall',
            'mask': occupied.toRadixString(16).padLeft(16, '0'),
          });
          for (var ms = 0; ms < settleMs; ms += 20) {
            await ble.advance(tester, 20);
          }
        }

        Future<void> openGames() async {
          await tester.pumpWidget(
            GameHistoryViewScope(
              ingestion: owner,
              child: MaterialApp(home: GameLibraryScreen(repository: repo)),
            ),
          );
          await tester.pump();
        }

        Future<List<GameArchive>> readSaved() async =>
            (await tester.runAsync(store.load))!.games;
        int historyWrites() => ble.sessionWrites
            .where(
              (packet) =>
                  packet.kind == ConnectionSessionKind.object &&
                  packet.code == ConnectionGameHistoryCodec.objectOpcode,
            )
            .length;
        int lineQueries() => ble.sessionWrites
            .where(
              (packet) =>
                  packet.kind == ConnectionSessionKind.control &&
                  packet.code == ConnectionSessionControl.query &&
                  packet.sequence == 45,
            )
            .length;
        List<CurrentGameSyncOpcode> historyOpcodes() {
          final assembler = ConnectionGameHistoryAssembler();
          final opcodes = <CurrentGameSyncOpcode>[];
          for (final packet in ble.sessionWrites.where(
            (packet) =>
                packet.kind == ConnectionSessionKind.object &&
                packet.code == ConnectionGameHistoryCodec.objectOpcode,
          )) {
            final frameBytes = assembler.accept(packet.body);
            if (frameBytes == null) continue;
            final frame = GameHistoryFrame.decode(frameBytes);
            opcodes.add(
              CurrentGameSyncOpcode.values.singleWhere(
                (opcode) => opcode.wireValue == frame.opcode,
              ),
            );
          }
          return opcodes;
        }

        try {
          // Attach the phone to a game already in progress. The board creates
          // and saves every move through ordinary Hall lift/placement.
          await hall(1000);
          final board = await ble.frame(tester);
          final map = (board['logical_to_physical'] as List).cast<int>();
          Future<void> move(int from, int to) async {
            occupied &= ~(BigInt.one << map[from]);
            await hall(100);
            occupied |= BigInt.one << map[to];
            await hall(2400);
          }

          await move(52, 36); // e2–e4
          if (openFirst) {
            // Reproduce a reconnect where Home and State45 arrive first and
            // the initial complete archive is imported before State46.
            ble.holdSessionPacket = (packet) =>
                packet.kind == ConnectionSessionKind.state &&
                packet.code == SettingsStateWireCodec.playerPaletteStateCode;
          }
          owner.start();
          expect(
            await ble.completeTransaction(tester, service.connect(deviceId)),
            true,
          );
          await ble.advanceUntil(
            tester,
            () => service.productReady,
            'paired owner ready',
          );
          await ble.completeTransaction(tester, owner.idle, timeoutMs: 120000);
          final previous = (await readSaved()).single;
          expect(previous.currentPly, 1);
          if (openFirst) expect(previous.appearance, isNull);
          if (openFirst) {
            await openGames();
            final row = find.byKey(
              ValueKey('game-library-game-${previous.libraryId}'),
            );
            await ble.advanceUntil(
              tester,
              () => row.evaluate().isNotEmpty,
              'saved game row',
            );
            await tester.tap(row);
            await ble.advanceUntil(
              tester,
              () => find.byType(PostGameReviewScreen).evaluate().isNotEmpty,
              'current review route',
            );
            final beforePalette = historyOpcodes();
            final heldPalette = ble.held
                .where(
                  (packet) =>
                      packet.sessionPacket?.kind ==
                          ConnectionSessionKind.state &&
                      packet.sessionPacket?.code ==
                          SettingsStateWireCodec.playerPaletteStateCode,
                )
                .map((packet) => packet.sessionPacket!)
                .toList();
            expect(
              heldPalette,
              isNotEmpty,
              reason: 'real State46 was withheld',
            );
            final livePalette = SettingsStateWireCodec.tryDecodePlayerPalette(
              heldPalette.first.body,
            )!;
            ble.holdSessionPacket = null;
            ble.releaseWhere(
              (packet) =>
                  packet.sessionPacket?.kind == ConnectionSessionKind.state &&
                  packet.sessionPacket?.code ==
                      SettingsStateWireCodec.playerPaletteStateCode,
            );
            await ble.advanceUntil(
              tester,
              () => repo.snapshot.games.any(
                (game) =>
                    game.gameId == previous.gameId && game.appearance != null,
              ),
              'late first palette attaches to the same one-ply archive',
            );
            await ble.advanceUntil(
              tester,
              () =>
                  tester
                      .widget<PostGameReviewScreen>(
                        find.byType(PostGameReviewScreen),
                      )
                      .archive
                      .appearance !=
                  null,
              'the open Review observes the captured appearance',
            );
            final visible = tester
                .widget<PostGameReviewScreen>(find.byType(PostGameReviewScreen))
                .archive;
            expect(visible.currentPly, 1);
            expect(visible.lineRevision, previous.lineRevision);
            expect(visible.positions, hasLength(2));
            final appearance = visible.appearance!;
            expect(
              appearance.firstPlayer,
              livePalette.values['GAME_FIRST_PLAYER'],
            );
            expect(
              appearance.p1EndPieceWheel,
              livePalette.values['P1_END_PIECE_WHEEL'],
            );
            expect(
              appearance.p2EndPieceWheel,
              livePalette.values['P2_END_PIECE_WHEEL'],
            );
            expect(
              PostGameReviewTimeline(
                visible,
              ).boardSnapshotAt(0).playerColorsConfirmed,
              isTrue,
            );
            expect(
              historyOpcodes().sublist(beforePalette.length),
              <CurrentGameSyncOpcode>[
                CurrentGameSyncOpcode.begin,
                CurrentGameSyncOpcode.archiveAck,
              ],
              reason: 'palette refresh re-ACKs cursor without replaying DATA',
            );
          }
          await ble.advanceUntil(
            tester,
            () => service.latestHomeState?.physicalMovePrompt != null,
            'Black CPU prompt',
          );
          expect(service.latestHomeState!.physicalStatus.rotated, isTrue);
          final prompt = service.latestHomeState!.physicalMovePrompt!;
          final queries = lineQueries();
          var withheld = 0;
          // Drop the move publication. A later deliberate Query still receives
          // the board's normal reply, including the current publication number.
          ble.dropSessionPacket = (packet) {
            final drop =
                packet.kind == ConnectionSessionKind.state &&
                packet.code == 45 &&
                lineQueries() == queries;
            if (drop) ++withheld;
            return drop;
          };
          await move(prompt.fromSquare, prompt.toSquare);
          expect(withheld, greaterThan(0));
          final home = service.latestHomeState!.position;
          expect(
            home.fen.split(' ').first,
            isNot(previous.positions.last.fen.split(' ').first),
          );
          if (!openFirst) await openGames();
          await ble.advanceUntil(
            tester,
            () => repo.snapshot.games.any(
              (g) => g.gameId == previous.gameId && g.currentPly == 2,
            ),
            'same game advances from the board log',
            timeoutMs: 120000,
          );
          await ble.completeTransaction(tester, owner.idle, timeoutMs: 120000);
          final updated = (await readSaved()).single;
          expect(updated.gameId, previous.gameId);
          expect(updated.lineRevision, greaterThan(previous.lineRevision));
          expect(updated.currentPly, 2);
          expect(
            updated.positions.last.fen.split(' ').take(4),
            home.fen.split(' ').take(4),
          );
          final oldPosition = HomeChessPosition.tryParse(
            previous.positions.last.fen,
          )!;
          final movedPawn =
              oldPosition.pieces[prompt.fromSquare]!.toLowerCase() == 'p';
          final captured = oldPosition.pieces.containsKey(prompt.toSquare);
          expect(updated.transitions.last.from, prompt.fromSquare);
          expect(updated.transitions.last.to, prompt.toSquare);
          expect(
            int.parse(updated.positions.last.fen.split(' ')[4]),
            movedPawn || captured ? 0 : oldPosition.halfmoveClock + 1,
          );
          if (openFirst) {
            await ble.advanceUntil(
              tester,
              () =>
                  tester
                      .widget<PostGameReviewScreen>(
                        find.byType(PostGameReviewScreen),
                      )
                      .archive
                      .currentPly ==
                  2,
              'updated visible Review',
            );
          }
          final before = historyWrites();
          for (var i = 0; i < 3; ++i) {
            expect(
              await ble.completeTransaction(
                tester,
                service.requestCurrentHomeStateSnapshot(deviceId),
              ),
              true,
            );
            await ble.advance(tester, 1000);
          }
          await ble.completeTransaction(tester, owner.idle);
          expect(
            historyWrites(),
            before,
            reason: 'unchanged Home must not start another archive pull',
          );
        } finally {
          await tester.pumpWidget(const SizedBox.shrink());
          await ble.completeTransaction(
            tester,
            owner.close(),
            timeoutMs: 120000,
          );
          if (service.isConnected) {
            await ble.completeTransaction(tester, service.disconnect());
          }
          await ble.disposeJourney(tester, service);
          await tester.runAsync(repo.close);
          await tester.runAsync(() => dir.delete(recursive: true));
        }
      },
      skip: Platform.environment['LITCH_VIRTUAL_BRIDGE'] == null,
    );
  }
}
