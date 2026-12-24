// SPDX-License-Identifier: MPL-2.0
// Copyright (c) Foxie Products, LLC

import 'dart:typed_data';

import 'object_framing.dart';

/// Compatibility adapter for OTA control and retained-latest status.
abstract final class OtaFraming {
  static const version = ObjectFraming.version;
  static const beginFlag = ObjectFraming.beginFlag;
  static const endFlag = ObjectFraming.endFlag;

  static List<Uint8List> encodeControl(
    Uint8List control, {
    required int maximumBodyBytes,
    required int maximumControlBytes,
  }) => ObjectFraming.encode(
    control,
    maximumBodyBytes: maximumBodyBytes,
    maximumBytes: maximumControlBytes,
  );
}

class OtaStatusAssembler {
  OtaStatusAssembler({required this.maximumStatusBytes})
    : _assembler = ObjectAssembler(
        maximumBytes: maximumStatusBytes,
        replaceIncomplete: true,
      );
  static const version = OtaFraming.version;
  static const beginFlag = OtaFraming.beginFlag;
  static const endFlag = OtaFraming.endFlag;
  final int maximumStatusBytes;
  final ObjectAssembler _assembler;

  void clear() => _assembler.clear();
  Uint8List? accept(Uint8List fragment) => _assembler.accept(fragment);
}
