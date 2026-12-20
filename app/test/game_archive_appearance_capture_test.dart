import 'dart:io';

import 'package:flutter_reactive_ble/flutter_reactive_ble.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:litch_mobile/src/services/connection_session.dart';
import 'package:litch_mobile/src/services/game_archive_appearance_capture.dart';
import 'package:litch_mobile/src/services/game_library_repository.dart';
import 'package:litch_mobile/src/services/game_library_store.dart';
import 'package:litch_mobile/src/services/litch_ble_service.dart';

import 'support/memory_ota_target_store.dart';

class _UnobservedPublisherService extends LitchBleService {
  _UnobservedPublisherService()
    : super(ble: _UnusedBle(), pendingOtaStore: MemoryOtaTargetStore());
  int opens = 0;
  @override
  bool get productReady => true;
  @override
  Future<ConnectionSession?> openConnectionSession(String deviceId) async {
    opens++;
    throw StateError(
      'Optional capture must not probe an unobserved publisher.',
    );
  }
}

class _UnusedBle implements FlutterReactiveBle {
  @override
  dynamic noSuchMethod(Invocation invocation) => super.noSuchMethod(invocation);
}

void main() {
  test(
    'missing typed publishers never open a session or delay legacy history',
    () async {
      final directory = await Directory.systemTemp.createTemp(
        'litch-palette-no-probe-',
      );
      final repository = GameLibraryRepository(GameLibraryStore(directory));
      final ble = _UnobservedPublisherService();
      try {
        expect(ble.hasCurrentGameAppearancePublishers, isFalse);
        final capture = GameArchiveAppearanceCapture(repository: repository);
        for (var i = 0; i < 3; i++) {
          expect(
            await capture.begin(
              ble: ble,
              deviceId: 'board',
              boardIdentity: 'enrolled-board',
              isCurrent: () => true,
            ),
            isNull,
          );
        }
        expect(ble.opens, 0);
      } finally {
        await ble.dispose();
        await repository.close();
        await directory.delete(recursive: true);
      }
    },
  );
}
