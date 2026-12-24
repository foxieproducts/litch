// SPDX-License-Identifier: MPL-2.0
// Copyright (c) Foxie Products, LLC

import 'dart:typed_data';

import '../cortex/ota_framing.dart';

/// Shared-session adapter identifiers for the existing verified OTA owner.
final class ConnectionOtaCodec {
  const ConnectionOtaCodec._();

  static const int dataObjectOpcode = 0x31;
  static const int controlObjectOpcode = 0x32;
  static const int version = OtaFraming.version;
  static const int beginFlag = OtaFraming.beginFlag;
  static const int endFlag = OtaFraming.endFlag;
  static const int maximumControlBytes = 191;

  static List<Uint8List> encodeControl(
    Uint8List control, {
    required int maximumBodyBytes,
  }) {
    return OtaFraming.encodeControl(
      control,
      maximumBodyBytes: maximumBodyBytes,
      maximumControlBytes: maximumControlBytes,
    );
  }
}
