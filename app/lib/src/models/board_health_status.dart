import 'dart:convert';
import 'dart:typed_data';
import 'home_board_snapshot.dart';
import 'runtime_health_snapshot.dart';

/// Presentation only: failed reads and past restart history are not proof of
/// a current fault. Firmware remains the sensor/power and recovery authority.
bool boardHealthNeedsAttention(
  RuntimeHealthResult? health, {
  HomePersistenceDegradation? persistence,
  bool sessionOnly = false,
}) =>
    persistence == HomePersistenceDegradation.storageIo ||
    switch (health) {
      RuntimeHealthAvailable(:final snapshot) => switch (snapshot.state) {
        RuntimeHealthState.degradedUsable ||
        RuntimeHealthState.inputPaused ||
        RuntimeHealthState.protectionLatched => true,
        RuntimeHealthState.healthy || RuntimeHealthState.unknown => false,
      },
      _ => false,
    };

class ConnectionRuntimeHealthState {
  const ConnectionRuntimeHealthState(this.snapshot);
  final RuntimeHealthSnapshot snapshot;

  static ConnectionRuntimeHealthState? tryParse(Uint8List body) {
    if (body.length != 6 || body[0] != 1 || body[3] > 3) return null;
    final data = ByteData.sublistView(body);
    final stateCode = body[3];
    return ConnectionRuntimeHealthState(
      RuntimeHealthSnapshot(
        revision: data.getUint16(1, Endian.little),
        stateCode: stateCode,
        state: switch (stateCode) {
          0 => RuntimeHealthState.healthy,
          1 => RuntimeHealthState.degradedUsable,
          2 => RuntimeHealthState.inputPaused,
          3 => RuntimeHealthState.protectionLatched,
          _ => RuntimeHealthState.unknown,
        },
        causeMask: data.getUint16(4, Endian.little),
      ),
    );
  }
}

class ConnectionBoardHealthContext {
  const ConnectionBoardHealthContext({
    required this.persistence,
    required this.sessionOnly,
    required this.resetReason,
    required this.bootCount,
    required this.watchdogRestarts,
  });
  final HomePersistenceDegradation? persistence;
  final bool sessionOnly;
  final int resetReason;
  final int bootCount;
  final int watchdogRestarts;

  static ConnectionBoardHealthContext? tryParse(Uint8List body) {
    if (body.length != 10 ||
        body[0] & 0xc0 != 0x40 ||
        body[0] & 0x38 != 0 ||
        body[0] & 0x03 > 2) {
      return null;
    }
    final data = ByteData.sublistView(body);
    return ConnectionBoardHealthContext(
      persistence: switch (body[0] & 0x03) {
        1 => HomePersistenceDegradation.quarantinedRecord,
        2 => HomePersistenceDegradation.storageIo,
        _ => null,
      },
      sessionOnly: body[0] & 0x04 != 0,
      resetReason: body[1],
      bootCount: data.getUint32(2, Endian.little),
      watchdogRestarts: data.getUint32(6, Endian.little),
    );
  }
}

class BoardHealthStatus {
  const BoardHealthStatus({
    required this.runtimeHealth,
    this.persistence,
    required this.resetReason,
    required this.bootCount,
    required this.watchdogRestarts,
    this.sessionOnly = false,
  });
  final RuntimeHealthSnapshot runtimeHealth;
  final HomePersistenceDegradation? persistence;
  final bool sessionOnly;
  final int resetReason;
  final int bootCount;
  final int watchdogRestarts;
  bool get watchdogRestart => resetReason >= 5 && resetReason <= 7;

  static BoardHealthStatus fromConnectionState(
    ConnectionRuntimeHealthState runtime,
    ConnectionBoardHealthContext context,
  ) {
    return BoardHealthStatus(
      runtimeHealth: runtime.snapshot,
      persistence: context.persistence,
      sessionOnly: context.sessionOnly,
      resetReason: context.resetReason,
      bootCount: context.bootCount,
      watchdogRestarts: context.watchdogRestarts,
    );
  }

  static BoardHealthStatus? tryParse(String line) {
    if (line.length > 191) return null;
    try {
      final dynamic data = jsonDecode(line);
      if (data is! Map<String, dynamic> ||
          data['event'] != 'board_health' ||
          data['v'] != 1) {
        return null;
      }
      final dynamic token = data['h'];
      final RuntimeHealthSnapshot? health = token is String
          ? RuntimeHealthSnapshot.fromToken(token)
          : null;
      if (health == null ||
          !const <String>['n', 'q', 'i'].contains(data['ps'])) {
        return null;
      }
      for (final String key in const <String>['rr', 'boot', 'wd']) {
        if (data[key] is! int || data[key] < 0 || data[key] > 0xffffffff) {
          return null;
        }
      }
      if (data.containsKey('sd') && data['sd'] != 0 && data['sd'] != 1) {
        return null;
      }
      return BoardHealthStatus(
        runtimeHealth: health,
        sessionOnly: data['sd'] == 1,
        persistence: data['ps'] == 'q'
            ? HomePersistenceDegradation.quarantinedRecord
            : data['ps'] == 'i'
            ? HomePersistenceDegradation.storageIo
            : null,
        resetReason: data['rr'] as int,
        bootCount: data['boot'] as int,
        watchdogRestarts: data['wd'] as int,
      );
    } catch (_) {
      return null;
    }
  }
}

String persistenceLossMessage(
  HomePersistenceDegradation persistence, {
  bool sessionOnly = false,
}) => sessionOnly && persistence == HomePersistenceDegradation.storageIo
    ? 'Saving is unavailable for this session. This session’s settings and game progress will be lost when the board turns off.'
    : switch (persistence) {
        HomePersistenceDegradation.quarantinedRecord =>
          'A saved game could not be restored. The board started a new game and is repairing its saved copy.',
        HomePersistenceDegradation.storageIo =>
          'The board could not confirm a saved copy. Recent changes may be lost when the board turns off.',
      };

/// Previous-boot crash clues. The wire format contains no stack contents.
class SupportCrashEvidence {
  const SupportCrashEvidence._(
    this.flags,
    this.core,
    this.category,
    this.cause,
    this.pc,
    this.returnPc,
    this.sampleMs,
    this.freeHeap,
    this.minHeap,
    this.stackBytes,
    this.otaReceived,
    this.elfId,
  );

  final int flags, core, category, cause, pc, returnPc;
  final int sampleMs, freeHeap, minHeap, stackBytes, otaReceived;
  final String elfId;

  bool has(int flag) => flags & flag != 0;

  static bool _executable(int pc) =>
      (pc >= 0x40000000 && pc < 0x40070000) ||
      (pc >= 0x40370000 && pc < 0x403e0000) ||
      (pc >= 0x42000000 && pc < 0x44000000);

  static SupportCrashEvidence decode(Uint8List bytes) {
    if (bytes.length != 44 ||
        bytes[0] != 1 ||
        !const <int>{0, 1, 255}.contains(bytes[2])) {
      throw const FormatException('Invalid crash evidence');
    }
    final flags = bytes[1];
    final data = ByteData.sublistView(bytes);
    final words = <int>[
      for (var i = 0; i < 8; i++) data.getUint32(4 + i * 4, Endian.little),
    ];
    final elf = bytes.sublist(36);
    final classified = flags & 0x80 != 0;
    final abort = flags & 0x20 != 0;
    final reason = words[0];
    final validClass =
        !classified ||
        (abort
            ? bytes[3] == 3 && reason >= 0x100 && reason <= 0x104
            : switch (reason) {
                1 => bytes[3] == 0,
                2 || 3 || 4 || 7 => bytes[3] == 4,
                5 => bytes[3] == 1 && bytes[2] == 0,
                6 => bytes[3] == 1 && bytes[2] == 1,
                _ => false,
              });
    if ((flags & 0x81 == 0 && words[0] != 0) ||
        (classified && flags & 1 != 0) ||
        (flags & 1 != 0 && bytes[3] != 4) ||
        (abort && flags & 1 != 0) ||
        (abort && flags & 6 != 0 && !classified) ||
        (abort && flags & 4 != 0) ||
        (abort && flags & 2 != 0 && reason != 0x100 && reason != 0x104) ||
        (classified && !abort && flags & 6 != 0) ||
        !validClass ||
        (flags & 2 == 0 ? words[1] != 0 : !_executable(words[1])) ||
        (flags & 4 == 0 ? words[2] != 0 : !_executable(words[2])) ||
        (flags & 8 == 0 && words.sublist(3, 7).any((v) => v != 0)) ||
        (flags & 16 == 0 && words[7] != 0) ||
        (flags & 64 == 0 && elf.any((v) => v != 0))) {
      throw const FormatException('Invalid crash evidence fields');
    }
    return SupportCrashEvidence._(
      flags,
      bytes[2],
      bytes[3],
      words[0],
      words[1],
      words[2],
      words[3],
      words[4],
      words[5],
      words[6],
      words[7],
      elf.map((v) => v.toRadixString(16).padLeft(2, '0')).join(),
    );
  }

  Map<String, Object> toJson() => <String, Object>{
    'version': 1,
    'flags': flags,
    'core': core,
    'category': category,
    if (has(1) && !has(32)) 'cause': cause,
    if (has(128)) 'classified_reason': cause,
    if (has(2)) 'pc': pc,
    if (has(4)) 'return_pc': returnPc,
    if (has(8)) ...<String, Object>{
      'sample_ms': sampleMs,
      'free_internal_heap': freeHeap,
      'min_internal_heap': minHeap,
      'loop_stack_min_bytes': stackBytes,
    },
    if (has(16)) 'ota_received': otaReceived,
    if (has(64)) 'elf_id': elfId,
  };
}

class SupportIncident {
  SupportIncident._(this.fields, this.crash);
  final Map<String, Object> fields;
  final SupportCrashEvidence? crash;
  // Only structured board-owned numeric state and occupancy masks. Never copy
  // arbitrary console lines, names, credentials, FEN or move history.
  static const List<String> scalarKeys = <String>[
    'rr',
    'boot',
    'wd',
    'up',
    'prior',
    'prior_up',
    'phase',
    'variant',
    'hc',
    'se',
    'be',
    'flags',
    'saved',
    'failed',
    'prior_phase',
    'prior_variant',
    'prior_hc',
    'prior_se',
    'prior_flags',
  ];
  static const List<String> masks = <String>[
    'expected',
    'observed',
    'prior_expected',
    'prior_observed',
  ];
  static SupportIncident? tryParse(String line, {SupportCrashEvidence? crash}) {
    if (line.length > 1023) return null;
    try {
      final dynamic data = jsonDecode(line);
      if (data is! Map<String, dynamic> ||
          data['event'] != 'support_incident' ||
          data['v'] != 1) {
        return null;
      }
      final Map<String, Object> fields = <String, Object>{};
      for (final String key in scalarKeys) {
        final dynamic value = data[key];
        if (value is! int || value < 0 || value > 0xffffffff) return null;
        fields[key] = value;
      }
      for (final String key in masks) {
        final dynamic value = data[key];
        if (value is! String || !RegExp(r'^[0-9A-Fa-f]{16}$').hasMatch(value)) {
          return null;
        }
        fields[key] = value;
      }
      for (final String key in const <String>[
        'stages',
        'stage_ms',
        'now_stages',
        'now_ms',
        'recent',
      ]) {
        final dynamic value = data[key];
        final int length = key == 'recent' ? 8 : 4;
        if (value is! List ||
            value.length != length ||
            value.any(
              (dynamic item) =>
                  item is! int ||
                  item < 0 ||
                  item > (key.endsWith('ms') ? 0xffffffff : 14),
            )) {
          return null;
        }
        fields[key] = List<int>.from(value);
      }
      return SupportIncident._(Map<String, Object>.unmodifiable(fields), crash);
    } catch (_) {
      return null;
    }
  }

  String get diagnosticText => jsonEncode(<String, Object>{
    ...fields,
    if (crash != null) 'crash': crash!.toJson(),
  });
}
