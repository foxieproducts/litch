import 'dart:typed_data';

import '../cortex/object_framing.dart';

/// Carries one existing current-game protocol frame through the shared Object
/// stream without changing that frame's transaction, sequence, or CRC rules.
final class ConnectionGameHistoryCodec {
  const ConnectionGameHistoryCodec._();

  static const int objectOpcode = 0x30;
  static const int receiptCode = 0x30;
  static const version = ObjectFraming.version;
  static const beginFlag = ObjectFraming.beginFlag;
  static const endFlag = ObjectFraming.endFlag;
  static const int maximumFrameBytes = 512;

  static List<Uint8List> encodeFrame(
    Uint8List frame, {
    required int maximumBodyBytes,
  }) => ObjectFraming.encode(
    frame,
    maximumBodyBytes: maximumBodyBytes,
    minimumBytes: 8,
    maximumBytes: maximumFrameBytes,
  );
}

final class ConnectionGameHistoryAssembler {
  final _assembler = ObjectAssembler(
    minimumBytes: 8,
    maximumBytes: ConnectionGameHistoryCodec.maximumFrameBytes,
  );

  void clear() => _assembler.clear();
  Uint8List? accept(Uint8List fragment) => _assembler.accept(fragment);
}
