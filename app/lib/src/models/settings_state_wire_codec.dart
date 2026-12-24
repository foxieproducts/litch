import 'dart:typed_data';

import '../cortex/settings_sync.dart';

final class SettingsStateSnapshot {
  const SettingsStateSnapshot({
    required this.settingsRevision,
    required this.values,
  });

  final int settingsRevision;
  final Map<String, Object> values;
}

final class SettingsStateWireCodec {
  const SettingsStateWireCodec._();

  static const int version = 2;
  static const int visibleCount = 39;
  static const int payloadBytes = 84;
  static const int fragmentBytes = 10;
  static const int firstStateCode = 14;
  static const int fragmentCount = 9;
  static const int lastStateCode = firstStateCode + 7;
  static const int styleStateCode = 39;
  static const int playerPaletteStateCode = 46;

  static SettingsStateSnapshot? tryDecodePlayerPalette(Uint8List bytes) {
    if (bytes.length != 8 ||
        bytes[0] != 1 ||
        (bytes[7] != 1 && bytes[7] != 2)) {
      return null;
    }
    return SettingsStateSnapshot(
      settingsRevision: ByteData.sublistView(bytes).getUint32(1, Endian.little),
      values: Map.unmodifiable(<String, Object>{
        'P1_END_PIECE_WHEEL': bytes[5],
        'P2_END_PIECE_WHEEL': bytes[6],
        'P1_PIECE_WHEEL': bytes[5],
        'P2_PIECE_WHEEL': bytes[6],
        'GAME_FIRST_PLAYER': bytes[7],
      }),
    );
  }

  // Separate additive State; the deployed 84-byte snapshot stays unchanged.
  static const int bootDisplayStateCode = 44;
  static const List<String> bootDisplayValues = <String>[
    'fox',
    'artwork',
    'off',
  ];
  static const int assistanceStateCode = 43;
  static const List<String> assistanceKeys = <String>[
    'P1_LEGAL_MOVES',
    'P2_LEGAL_MOVES',
    'P1_CHECK_CUE',
    'P2_CHECK_CUE',
    'P1_AUTO_HINTS',
    'P2_AUTO_HINTS',
  ];
  static const List<String> extensionKeys = <String>[
    ...assistanceKeys,
    'BOOT_DISPLAY',
    'PIECE_WAKE_ENABLED',
  ];
  static const List<String> hintStyleValues = <String>[
    'foxie_sweep',
    'player_clockwise',
    'none',
    'beachball',
    'cauldron_brewing',
  ];
  static int fragmentIndex(int code) => code == styleStateCode
      ? 8
      : code >= firstStateCode && code <= lastStateCode
      ? code - firstStateCode
      : -1;
  static int fragmentCode(int index) =>
      index < 8 ? firstStateCode + index : styleStateCode;
  static int fragmentLength(int index) => index < 8 ? fragmentBytes : 4;
  static bool acceptsCode(int code) =>
      code == styleStateCode ||
      (code >= firstStateCode && code <= lastStateCode);
  static const int mutationOpcode = 24;
  static const String noSettling = 'no_settling';
  static Uint8List get requestNoSettlingReadback => Uint8List.fromList([3, 6]);
  static Uint8List get requestPieceWakeReadback => Uint8List.fromList([4, 48]);
  static const Set<int> retiredVisibleIndices = <int>{26, 27, 32, 33};

  static const List<String> _prefixKeys = <String>[
    'BRIGHTNESS',
    'WHITE_SQUARES_ON',
    'P1_PIECE_WHEEL',
    'P2_PIECE_WHEEL',
    'TURN_ANIM_STYLE',
    'CHECKMATE_ANIM_STYLE',
    'MOVE_CONFIRM',
    'VS_CPU_LEVEL',
    'HINT_LEVEL',
    'VS_CPU_PLAYER',
    'BOARD_ROTATE',
    'GAME_FIRST_PLAYER',
    'TIMER',
    'SLEEP_TIMEOUT',
    'RGBW_COOL_TO_WARM_THRESHOLD',
    'USB_CC_THRESH_500',
    'USB_CC_THRESH_1500',
    'USB_CC_THRESH_3000',
    'BLE_ENABLED',
    'TAKEBACK_GRACE_SECONDS',
    'MOTION_WAKE_ENABLED',
    'MOTION_WAKE_MODE',
    'MOTION_WAKE_THRESHOLD_MG',
    'MOTION_WAKE_DURATION_MS',
    'TAP_WAKE_THRESHOLD_MG',
    'TAP_WAKE_SHOCK_MS',
    '', // Reserved retired P1-X enable; supported S3 wake is hardware policy.
    '', // Reserved retired hold setting; release sampling owns wake timing.
    'BOARD_SETUP_ASSISTANCE',
    'MINIMAL_ANIMATIONS',
    'SETTLE_ANIM_STYLE',
    'AUTO_BRIGHTNESS',
    '', // Reserved retired field; later settings keep their wire indices.
    '', // Reserved retired button-emulation field.
    'LIGHT_SQUARE_MODE',
    'LIGHT_SQUARE_HUE',
    'LIGHT_SQUARE_BRIGHTNESS',
  ];
  static const List<String> visibleKeys = <String>[
    ..._prefixKeys,
    'HINT_THINKING_STYLE',
    'PROMOTION_MODE',
  ];
  static const List<String> mutationKeys = <String>[
    ..._prefixKeys,
    'P1_END_PIECE_WHEEL',
    'P2_END_PIECE_WHEEL',
    'HINT_THINKING_STYLE',
    'PROMOTION_MODE',
    ...assistanceKeys,
    'BOOT_DISPLAY',
    'PIECE_WAKE_ENABLED',
  ];

  static const Map<int, List<String>> _enumValues = <int, List<String>>{
    4: <String>[
      'active_end_only',
      'active_end_pingpong_sides',
      'both_ends',
      'side_middle_band',
      'away_from_active_end',
      'none',
    ],
    5: <String>[
      'fireworks',
      'fire-lob',
      'ripple-bloom',
      'winner-sweep',
      'winner-constellation',
    ],
    6: <String>[
      'settle_2s',
      'settle_5s',
      'press_circle_to_confirm',
      noSettling,
    ],
    13: <String>['5m', '30m', '60m', 'disabled'],
    21: <String>['motion', 'tap', 'motion_and_tap'],
    30: <String>[
      'landing_flash',
      'mini_orbit',
      'ripple',
      'none',
      'rainbow_orbit',
    ],
    34: <String>['white', 'color'],
    39: hintStyleValues,
    40: <String>['queen', 'choose'],
    47: bootDisplayValues,
  };

  static const Set<int> _boolIndices = <int>{
    1,
    10,
    18,
    20,
    26,
    28,
    29,
    31,
    41,
    42,
    43,
    44,
    45,
    46,
    48,
  };

  static SettingsStateSnapshot? tryDecode(Uint8List bytes) {
    if (bytes.length != payloadBytes || visibleKeys.length != visibleCount) {
      return null;
    }
    final data = ByteData.sublistView(bytes);
    final values = <String, Object>{};
    for (var index = 0; index < 37; index += 1) {
      final normalized = data.getUint16(4 + index * 2, Endian.little);
      if (retiredVisibleIndices.contains(index)) {
        if (normalized != 0) return null;
        continue;
      }
      final enumValues = _enumValues[index];
      if (enumValues != null) {
        if (normalized >= enumValues.length) return null;
        values[visibleKeys[index]] = enumValues[normalized];
      } else if (_boolIndices.contains(index)) {
        if (normalized > 1) return null;
        values[visibleKeys[index]] = normalized != 0;
      } else {
        values[visibleKeys[index]] = normalized;
      }
    }
    final style = data.getUint16(80, Endian.little);
    if (style >= hintStyleValues.length) return null;
    values['HINT_THINKING_STYLE'] = hintStyleValues[style];
    final promotion = data.getUint16(82, Endian.little);
    if (promotion > 1) return null;
    values['PROMOTION_MODE'] = promotion == 0 ? 'queen' : 'choose';
    values['P1_END_PIECE_WHEEL'] = bytes[78];
    values['P2_END_PIECE_WHEEL'] = bytes[79];
    return SettingsStateSnapshot(
      settingsRevision: data.getUint32(0, Endian.little),
      values: Map.unmodifiable(values),
    );
  }

  static Uint8List? tryEncodeMutation(String key, Object value) {
    final index = mutationKeys.indexOf(key);
    if (index < 0 || key.isEmpty) return null;
    int? normalized;
    final enumValues = _enumValues[index];
    if (enumValues != null) {
      if (value is String) {
        final option = enumValues.indexOf(value);
        if (option >= 0) normalized = option;
      }
    } else if (_boolIndices.contains(index)) {
      if (value is bool) normalized = value ? 1 : 0;
    } else if (value is int && value >= 0 && value <= 0xffff) {
      normalized = value;
    }
    if (normalized == null) return null;
    final body = Uint8List(4);
    body[0] = version;
    body[1] = index;
    ByteData.sublistView(body).setUint16(2, normalized, Endian.little);
    return body;
  }
}

/// Only the product understands the payload and which extensions may be
/// absent on older boards. Cortex keeps the fragment and revision history.
final class SettingsStateWireAssembler {
  static const _assistance = SettingsStateWireCodec.assistanceStateCode;
  static const _boot = SettingsStateWireCodec.bootDisplayStateCode;
  static const _count = SettingsStateWireCodec.fragmentCount;

  final _sync = RevisionedStateAssembler<SettingsStateSnapshot>(
    fragmentCodes: List.generate(_count, SettingsStateWireCodec.fragmentCode),
    fragmentLengths: List.generate(
      _count,
      SettingsStateWireCodec.fragmentLength,
    ),
    decode: SettingsStateWireCodec.tryDecode,
    revisionOf: (snapshot) => snapshot.settingsRevision,
    extensions: {_assistance: _decodeAssistance, _boot: _decodeBoot},
    join: _join,
  );

  bool get isIncomplete => _sync.isIncomplete;
  void clear() => _sync.clear();

  SettingsStateSnapshot? accept({
    required int code,
    required int revision,
    required Uint8List body,
  }) => _sync.accept(code: code, revision: revision, body: body);

  static SettingsStateSnapshot? _decodeBoot(Uint8List body) {
    const options = SettingsStateWireCodec.bootDisplayValues;
    if ((body.length != 6 || body[0] != 1) &&
        (body.length != 7 || body[0] != 2)) {
      return null;
    }
    final bool pieceWake = body.length == 7;
    if (body[5] >= options.length || (pieceWake && body[6] > 1)) {
      return null;
    }
    return SettingsStateSnapshot(
      settingsRevision: ByteData.sublistView(body).getUint32(1, Endian.little),
      values: {
        'BOOT_DISPLAY': options[body[5]],
        if (pieceWake) 'PIECE_WAKE_ENABLED': body[6] != 0,
      },
    );
  }

  static SettingsStateSnapshot? _decodeAssistance(Uint8List body) {
    const keys = SettingsStateWireCodec.assistanceKeys;
    if (body.length != 6 || body[0] != 1 || (body[5] & 0xc0) != 0) {
      return null;
    }
    return SettingsStateSnapshot(
      settingsRevision: ByteData.sublistView(body).getUint32(1, Endian.little),
      values: {
        for (final (bit, key) in keys.indexed) key: (body[5] & (1 << bit)) != 0,
      },
    );
  }

  static SettingsStateSnapshot? _join(
    SettingsStateSnapshot base,
    Map<int, SettingsStateSnapshot> extensions,
  ) {
    final assistance = extensions[_assistance];
    final boot = extensions[_boot];
    // Cortex calls the join only when all observed extensions match the
    // base revision. Older boards can omit Boot Display or both extensions.
    if (assistance == null) return null;
    return SettingsStateSnapshot(
      settingsRevision: base.settingsRevision,
      values: Map.unmodifiable(<String, Object>{
        ...base.values,
        ...assistance.values,
        if (boot != null) ...boot.values,
      }),
    );
  }
}
