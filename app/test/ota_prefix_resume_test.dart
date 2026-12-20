import 'dart:async';
import 'dart:convert';
import 'dart:io';

import 'package:crypto/crypto.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:litch_mobile/src/services/ota/litch_firmware_uploader.dart';
import 'package:litch_mobile/src/services/ota/ota_status_event.dart';

void main() {
  late Directory dir;
  late File file;
  late List<int> image;
  setUpAll(() async {
    dir = await Directory.systemTemp.createTemp('litch-prefix-test-');
    image = List<int>.generate(700000, (i) => (i * 17 + 3) & 255);
    file = await File('${dir.path}/image.bin').writeAsBytes(image);
  });
  tearDownAll(() => dir.delete(recursive: true));

  for (final mode in ['resume', 'legacy', 'compact', 'wrong', 'unsolicited']) {
    test('prefix offer and $mode acknowledgement', () async {
      final events = StreamController<OtaStatusEvent>.broadcast(sync: true);
      addTearDown(events.close);
      void emit(Map<String, Object> payload) {
        events.add(
          OtaStatusEvent.decode(
            utf8.encode(jsonEncode(payload)),
            deviceId: 'board',
            generation: 1,
          )!,
        );
      }

      final controls = <Map<String, Object>>[];
      final written = <int>[];
      final uploader = LitchFirmwareUploader(
        connectionToken: 1,
        events: events.stream,
        beforeEnd: () async {},
        options: const LitchFirmwareUploadOptions(
          chunkBytes: 1024,
          maximumWindowBytes: 8192,
        ),
        sendControl: (p) async {
          controls.add(p);
          if (p['cmd'] == 'ota_begin') {
            emit(switch (mode) {
              'resume' => {'st': 'begin', 'rx': 651264, 'resumed': 1},
              'legacy' => {'st': 'begin', 'rx': 0},
              'compact' => {'b': 1},
              'wrong' => {'st': 'begin', 'rx': 659456, 'resumed': 1},
              _ => {'st': 'begin', 'rx': 651264},
            });
          }
          if (p['cmd'] == 'ota_end') emit({'st': 'done'});
          return true;
        },
        writeChunk: (bytes, {required reliable}) async {
          written.addAll(bytes);
          emit({
            'st': 'progress',
            'rx': written.length + (mode == 'resume' ? 651264 : 0),
          });
        },
      );
      final result = await uploader.upload(
        firmwareFile: file,
        totalBytes: image.length,
        resumeConfirmedBytes: 656205,
      );
      final offer = controls.first['r']! as String;
      final header = image
          .take(16)
          .map((v) => v.toRadixString(16).padLeft(2, '0'))
          .join();
      expect(
        offer,
        '0009f000$header${sha256.convert(image.take(651264).toList())}',
      );
      expect(offer, hasLength(104));
      if (mode == 'wrong' || mode == 'unsolicited') {
        expect(result, isA<OtaUploadFailed>());
        expect(written, isEmpty);
        expect(controls.map((p) => p['cmd']), isNot(contains('ota_end')));
      } else {
        expect(result, isA<OtaUploadFinalized>());
        expect(
          written,
          orderedEquals(image.skip(mode == 'resume' ? 651264 : 0)),
        );
        expect(controls.last['crc32'], isA<String>());
        // Compare the exact full-image CRC with an ordinary first attempt.
        final ordinaryEvents = StreamController<OtaStatusEvent>.broadcast(
          sync: true,
        );
        addTearDown(ordinaryEvents.close);
        Object? ordinaryCrc;
        var sent = 0;
        void ordinaryEmit(Map<String, Object> p) => ordinaryEvents.add(
          OtaStatusEvent.decode(
            utf8.encode(jsonEncode(p)),
            deviceId: 'board',
            generation: 2,
          )!,
        );
        final ordinary = LitchFirmwareUploader(
          connectionToken: 2,
          events: ordinaryEvents.stream,
          beforeEnd: () async {},
          options: const LitchFirmwareUploadOptions(
            chunkBytes: 1024,
            maximumWindowBytes: 8192,
          ),
          sendControl: (p) async {
            if (p['cmd'] == 'ota_begin') {
              expect(p.containsKey('r'), isFalse);
              ordinaryEmit({'st': 'begin', 'rx': 0});
            }
            if (p['cmd'] == 'ota_end') {
              ordinaryCrc = p['crc32'];
              ordinaryEmit({'st': 'done'});
            }
            return true;
          },
          writeChunk: (bytes, {required reliable}) async {
            sent += bytes.length;
            ordinaryEmit({'st': 'progress', 'rx': sent});
          },
        );
        expect(
          await ordinary.upload(firmwareFile: file, totalBytes: image.length),
          isA<OtaUploadFinalized>(),
        );
        expect(controls.last['crc32'], ordinaryCrc);
      }
    });
  }

  for (final confirmed in [0, 4096, 8191, 8192]) {
    test('sector guard at $confirmed confirmed bytes', () async {
      final events = StreamController<OtaStatusEvent>.broadcast(sync: true);
      addTearDown(events.close);
      Map<String, Object>? begin;
      final commands = <String>[];
      final uploader = LitchFirmwareUploader(
        connectionToken: 1,
        events: events.stream,
        sendControl: (p) async {
          commands.add(p['cmd']! as String);
          if (p['cmd'] == 'ota_begin') {
            begin = p;
            events.add(
              OtaStatusEvent.decode(
                utf8.encode('{"e":"busy_digest"}'),
                deviceId: 'board',
                generation: 1,
              )!,
            );
          }
          return true;
        },
        writeChunk: (bytes, {required reliable}) async =>
            fail('No image writes'),
      );
      final result = await uploader.upload(
        firmwareFile: file,
        totalBytes: image.length,
        resumeConfirmedBytes: confirmed,
      );
      expect(result, isA<OtaUploadFailed>());
      expect((result as OtaUploadFailed).retryableReadiness, isTrue);
      expect(commands, ['ota_begin']);
      if (confirmed < 8192) {
        expect(begin!.containsKey('r'), isFalse);
      } else {
        expect(begin!['r'], startsWith('00001000'));
      }
    });
  }

  test('changed source prevents even the resume Begin', () async {
    final events = StreamController<OtaStatusEvent>.broadcast(sync: true);
    addTearDown(events.close);
    final commands = <String>[];
    final uploader = LitchFirmwareUploader(
      connectionToken: 1,
      events: events.stream,
      beforeResumeOffer: () async => throw StateError('source changed'),
      beforeEnd: () async => fail('End must not be prepared'),
      sendControl: (p) async {
        commands.add(p['cmd']! as String);
        return true;
      },
      writeChunk: (bytes, {required reliable}) async => fail('No image writes'),
    );
    final result = await uploader.upload(
      firmwareFile: file,
      totalBytes: image.length,
      resumeConfirmedBytes: 656205,
    );
    expect(result, isA<OtaUploadFailed>());
    expect((result as OtaUploadFailed).retryableTransfer, isFalse);
    expect(commands, isEmpty);
  });

  test('a repeated Begin cannot authorize finalization', () async {
    final events = StreamController<OtaStatusEvent>.broadcast(sync: true);
    addTearDown(events.close);
    final commands = <String>[];
    void emit(Map<String, Object> p) => events.add(
      OtaStatusEvent.decode(
        utf8.encode(jsonEncode(p)),
        deviceId: 'board',
        generation: 1,
      )!,
    );
    final uploader = LitchFirmwareUploader(
      connectionToken: 1,
      events: events.stream,
      beforeEnd: () async => fail('End must not be prepared'),
      sendControl: (p) async {
        commands.add(p['cmd']! as String);
        if (p['cmd'] == 'ota_begin') emit({'st': 'begin', 'rx': 0});
        return true;
      },
      writeChunk: (bytes, {required reliable}) async {
        emit({'st': 'begin', 'rx': 0});
      },
    );
    final result = await uploader.upload(
      firmwareFile: file,
      totalBytes: image.length,
    );
    expect(result, isA<OtaUploadFailed>());
    expect((result as OtaUploadFailed).retryableTransfer, isFalse);
    expect(commands, ['ota_begin', 'ota_abort']);
  });

  test(
    'one confirmed checkpoint line records each stream start and threshold',
    () async {
      for (final confirmed in [0, 40960]) {
        final events = StreamController<OtaStatusEvent>.broadcast(sync: true);
        addTearDown(events.close);
        final diagnostics = <String>[];
        final progress = <double>[];
        final startRx = confirmed == 0 ? 0 : 36864;
        var received = 0;
        var sentOnFirstChunk = false;
        void emit(Map<String, Object> p) => events.add(
          OtaStatusEvent.decode(
            utf8.encode(jsonEncode(p)),
            deviceId: 'board',
            generation: 1,
          )!,
        );
        final uploader = LitchFirmwareUploader(
          connectionToken: 1,
          events: events.stream,
          beforeEnd: () async {},
          options: const LitchFirmwareUploadOptions(
            chunkBytes: 1024,
            maximumWindowBytes: 8192,
          ),
          sendControl: (payload) async {
            if (payload['cmd'] == 'ota_begin') {
              emit(
                confirmed == 0
                    ? {'st': 'begin', 'rx': 0}
                    : {'st': 'begin', 'rx': startRx, 'resumed': 1},
              );
            } else if (payload['cmd'] == 'ota_end') {
              emit({'st': 'done'});
            }
            return true;
          },
          writeChunk: (bytes, {required reliable}) async {
            received += bytes.length;
            if (!sentOnFirstChunk) {
              sentOnFirstChunk = true;
              expect(progress, [startRx / image.length]);
            }
            emit({'st': 'progress', 'rx': startRx + received});
          },
        );
        expect(
          await uploader.upload(
            firmwareFile: file,
            totalBytes: image.length,
            resumeConfirmedBytes: confirmed,
            onProgress: progress.add,
            onDiagnostics: diagnostics.add,
          ),
          isA<OtaUploadFinalized>(),
        );
        final checkpointLines = diagnostics
            .where((line) => line.startsWith('OTA stream checkpoint:'))
            .toList();
        expect(checkpointLines, [
          'OTA stream checkpoint: start_rx=$startRx '
              'rx=${startRx + 24576} total_bytes=${image.length}',
        ]);
        expect(
          diagnostics.singleWhere(
            (line) => line.startsWith('OTA upload metrics:'),
          ),
          contains('start_rx=$startRx'),
        );
        expect(progress.first, startRx / image.length);
        expect(progress.last, 1);
      }
    },
  );

  test(
    'interrupted attempt retains only confirmed pre-End receive bytes',
    () async {
      final events = StreamController<OtaStatusEvent>.broadcast(sync: true);
      final drops = StreamController<void>.broadcast(sync: true);
      addTearDown(events.close);
      addTearDown(drops.close);
      final commands = <String>[];
      var sent = 0;
      void emit(Map<String, Object> p) => events.add(
        OtaStatusEvent.decode(
          utf8.encode(jsonEncode(p)),
          deviceId: 'board',
          generation: 1,
        )!,
      );
      final uploader = LitchFirmwareUploader(
        connectionToken: 1,
        events: events.stream,
        disconnects: drops.stream,
        beforeEnd: () async => fail('End must not be prepared'),
        options: const LitchFirmwareUploadOptions(
          chunkBytes: 1024,
          maximumWindowBytes: 8192,
        ),
        sendControl: (p) async {
          commands.add(p['cmd']! as String);
          if (p['cmd'] == 'ota_begin') emit({'st': 'begin', 'rx': 0});
          return true;
        },
        writeChunk: (bytes, {required reliable}) async {
          sent += bytes.length;
          emit({'st': 'progress', 'rx': sent >= 656205 ? 656205 : sent});
          if (sent >= 656205) drops.add(null);
        },
      );
      final result = await uploader.upload(
        firmwareFile: file,
        totalBytes: image.length,
      );
      expect(result, isA<OtaUploadFailed>());
      final failure = result as OtaUploadFailed;
      expect(failure.retryableTransfer, isTrue);
      expect(failure.confirmedRxBytes, 656205);
      expect(commands, ['ota_begin', 'ota_abort']);
    },
  );
}
