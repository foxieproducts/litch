// SPDX-License-Identifier: MPL-2.0
// Copyright (c) Foxie Products, LLC

import 'dart:typed_data';

import '../cortex/ota_framing.dart';

/// Litch's reverse Object limit for a single retained OTA receipt.
final class ConnectionOtaStatusAssembler {
  static const int version = OtaFraming.version;
  static const int beginFlag = OtaFraming.beginFlag;
  static const int endFlag = OtaFraming.endFlag;
  static const int maximumStatusBytes = 224;

  final _assembler = OtaStatusAssembler(maximumStatusBytes: maximumStatusBytes);
  void clear() => _assembler.clear();
  Uint8List? accept(Uint8List fragment) => _assembler.accept(fragment);
}
