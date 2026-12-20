import 'dart:typed_data';

import 'package:flutter_test/flutter_test.dart';
import 'package:litch_mobile/src/models/home_assistance_state.dart';
import 'package:litch_mobile/src/models/home_board_snapshot.dart';
import 'package:litch_mobile/src/models/phone_move_receipt.dart';
import 'package:litch_mobile/src/services/connected_engine_provider.dart';
import 'package:litch_mobile/src/services/game_history_protocol.dart';

const _position =
    'rnbqkb1r/p1ppp2p/5n2/5p1Q/4PP1p/2P5/P1PP2P1/1RB1KBNR b Kkq -';
const _homeFen = '$_position 1 42';
const _engineFen = '$_position 0 1';

// Decode the real State 49 format, including its exact request-FEN checksum.
PhoneMoveReceipt _receipt({
  String requestFen = _engineFen,
  ConnectedEnginePurpose purpose = ConnectedEnginePurpose.cpu,
  int? duckOrigin,
  bool placementOnly = false,
  int promotionCode = 0,
}) {
  final body = Uint8List(10);
  final data = ByteData.sublistView(body);
  body[0] = 0x10 | purpose.wireValue | 8 | (duckOrigin == null ? 0 : 4);
  data.setUint16(1, 50, Endian.little);
  data.setUint32(
    3,
    GameHistoryCrc32.compute([...requestFen.codeUnits, duckOrigin ?? 255]),
    Endian.little,
  );
  final move =
      21 |
      (31 << 6) |
      (promotionCode << 12) |
      ((duckOrigin == null ? 64 : 33) << 15) |
      (placementOnly ? 1 << 22 : 0);
  data.setUint16(7, move & 0xffff, Endian.little);
  body[9] = move >> 16;
  return PhoneMoveReceipt.decode(body)!;
}

HomeBoardSnapshot _home({
  String fen = _homeFen,
  ConnectedEnginePurpose purpose = ConnectedEnginePurpose.cpu,
  int? duckOrigin,
}) => HomeBoardSnapshot(
  position: HomeChessPosition.tryParse(fen)!,
  gameStatus: HomeGameStatus(
    variant: duckOrigin == null ? 'classic' : 'duck',
    duckSquare: duckOrigin,
    duckMovePending: false,
    outcome: 'none',
    winner: 'none',
  ),
  physicalStatus: const HomePhysicalBoardStatus(placementMode: false),
  homeStateAction: purpose == ConnectedEnginePurpose.cpu
      ? HomeStateAction.cpu
      : HomeStateAction.idle,
  physicalMovePrompt: const HomePhysicalMovePrompt(
    fromSquare: 21,
    toSquare: 31,
    captureSquare: 31,
  ),
  assistance: HomeAssistanceState(
    requested: purpose == ConnectedEnginePurpose.manualHint,
    manualAvailable: true,
    coachingOwned: purpose == ConnectedEnginePurpose.coaching,
    presentation: HomeAssistancePresentation.ready,
    move: (from: 21, to: 31),
  ),
);

void main() {
  test('exact canonical request counters remain supported', () {
    expect(_receipt(requestFen: _homeFen).appliesTo(_home()), isTrue);
    expect(_receipt().appliesTo(_home(fen: _engineFen)), isTrue);
  });

  for (final purpose in ConnectedEnginePurpose.values) {
    test(
      '${purpose.name} receipt matches engine projection of Home counters',
      () {
        expect(
          _receipt(purpose: purpose).appliesTo(_home(purpose: purpose)),
          isTrue,
        );
      },
    );
  }

  test(
    'compatibility does not accept arbitrary request counter differences',
    () {
      for (final counters in ['2 42', '0 42', '1 1']) {
        expect(
          _receipt(requestFen: '$_position $counters').appliesTo(_home()),
          isFalse,
          reason: counters,
        );
      }
    },
  );

  test(
    'projection preserves placement, side, castling and en passant identity',
    () {
      final receipt = _receipt();
      for (final fen in [
        _homeFen.replaceFirst('5p1Q', '5pQ1'),
        _homeFen.replaceFirst(' b ', ' w '),
        _homeFen.replaceFirst('Kkq', 'Kq'),
        _homeFen.replaceFirst(' - ', ' a6 '),
      ]) {
        expect(receipt.appliesTo(_home(fen: fen)), isFalse, reason: fen);
      }
    },
  );

  test('Duck projection still requires the exact Duck origin and variant', () {
    final receipt = _receipt(duckOrigin: 32);
    expect(receipt.appliesTo(_home(duckOrigin: 32)), isTrue);
    expect(receipt.appliesTo(_home(duckOrigin: 34)), isFalse);
    expect(receipt.appliesTo(_home()), isFalse);
    expect(_receipt().appliesTo(_home(duckOrigin: 32)), isFalse);
  });

  test(
    'terminal, placement and watchdog states suppress matching receipts',
    () {
      final receipt = _receipt();
      final home = _home();
      expect(
        receipt.appliesTo(
          home.copyWith(
            gameStatus: const HomeGameStatus(
              variant: 'classic',
              duckSquare: null,
              duckMovePending: false,
              outcome: 'checkmate',
              winner: 'white',
            ),
          ),
        ),
        isFalse,
      );
      expect(
        receipt.appliesTo(
          home.copyWith(
            physicalStatus: const HomePhysicalBoardStatus(placementMode: true),
          ),
        ),
        isFalse,
      );
      expect(receipt.appliesTo(home.copyWith(watchdogRestart: true)), isFalse);
    },
  );

  test('CPU attribution requires the current physical prompt', () {
    final receipt = _receipt();
    final home = _home();
    expect(
      receipt.appliesTo(home.copyWith(clearPhysicalMovePrompt: true)),
      isFalse,
    );
    expect(
      receipt.appliesTo(home.copyWith(homeStateAction: HomeStateAction.idle)),
      isFalse,
    );
    expect(
      receipt.appliesTo(
        home.copyWith(
          physicalMovePrompt: const HomePhysicalMovePrompt(
            fromSquare: 21,
            toSquare: 36,
          ),
        ),
      ),
      isFalse,
    );
  });

  test('Hint attribution requires matching visible assistance', () {
    final receipt = _receipt(purpose: ConnectedEnginePurpose.manualHint);
    final home = _home(purpose: ConnectedEnginePurpose.manualHint);
    expect(receipt.appliesTo(home.copyWith(clearAssistance: true)), isFalse);
    expect(
      receipt.appliesTo(
        home.copyWith(homeStateAction: HomeStateAction.correction),
      ),
      isFalse,
    );
    expect(
      receipt.appliesTo(
        home.copyWith(
          assistance: const HomeAssistanceState(
            requested: true,
            manualAvailable: true,
            coachingOwned: false,
            presentation: HomeAssistancePresentation.ready,
            move: (from: 21, to: 36),
          ),
        ),
      ),
      isFalse,
    );
  });

  test(
    'Duck placement receipt binds to the staged chess move and visible Duck step',
    () {
      const purpose = ConnectedEnginePurpose.manualHint;
      final receipt = _receipt(
        requestFen: _homeFen,
        purpose: purpose,
        duckOrigin: 32,
        placementOnly: true,
      );
      const staged = HomeMoveSquares(fromSquare: 21, toSquare: 31);
      final humanPlacement = _home(purpose: purpose, duckOrigin: 32).copyWith(
        gameStatus: const HomeGameStatus(
          variant: 'duck',
          duckSquare: 32,
          duckMovePending: true,
          outcome: 'none',
          winner: 'none',
        ),
        homeStateAction: HomeStateAction.duck,
        duckRelocationPrompt: const HomeDuckRelocationPrompt(
          owner: HomeDuckRelocationOwner.human,
          fromSquare: 32,
        ),
        lastMoves: const HomeLastMoves(
          black: staged,
          mostRecent: HomeSide.black,
        ),
        assistance: const HomeAssistanceState(
          requested: true,
          manualAvailable: true,
          coachingOwned: false,
          presentation: HomeAssistancePresentation.duck,
          duckMove: (from: 32, to: 33),
        ),
      );
      expect(receipt.appliesTo(humanPlacement), isTrue);
      // A compound phone hint can also remain visible during its Duck step.
      expect(
        _receipt(purpose: purpose, duckOrigin: 32).appliesTo(humanPlacement),
        isTrue,
      );
      for (final wrong in [
        humanPlacement.copyWith(clearLastMoves: true),
        humanPlacement.copyWith(
          lastMoves: const HomeLastMoves(
            black: HomeMoveSquares(fromSquare: 21, toSquare: 29),
            mostRecent: HomeSide.black,
          ),
        ),
        humanPlacement.copyWith(clearAssistance: true),
        humanPlacement.copyWith(
          assistance: const HomeAssistanceState(
            requested: true,
            manualAvailable: true,
            coachingOwned: false,
            presentation: HomeAssistancePresentation.duck,
            duckMove: (from: 32, to: 34),
          ),
        ),
        humanPlacement.copyWith(
          duckRelocationPrompt: const HomeDuckRelocationPrompt(
            owner: HomeDuckRelocationOwner.cpu,
            fromSquare: 32,
            toSquare: 33,
          ),
        ),
        humanPlacement.copyWith(homeStateAction: HomeStateAction.correction),
        humanPlacement.copyWith(
          position: HomeChessPosition.tryParse(_engineFen),
        ),
      ]) {
        expect(receipt.appliesTo(wrong), isFalse);
      }
      expect(
        _receipt(
          requestFen: _homeFen,
          purpose: purpose,
          duckOrigin: 32,
          placementOnly: true,
          promotionCode: 4,
        ).appliesTo(humanPlacement),
        isFalse,
      );
      expect(
        receipt.appliesTo(_home(purpose: purpose, duckOrigin: 32)),
        isFalse,
      );
    },
  );
}
