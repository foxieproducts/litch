import 'dart:typed_data';

import '../cortex/object_framing.dart';

/// Carries one exact legacy or v2 Litchcraft packet through the shared Object
/// stream. Domain request ids, revisions, CRCs, and retry rules remain inside
/// the unchanged packet.
final class ConnectionLitchcraftCodec {
  const ConnectionLitchcraftCodec._();

  static const int objectOpcode = 0x40;
  static const int receiptCode = 0x40;
  static const version = ObjectFraming.version;
  static const beginFlag = ObjectFraming.beginFlag;
  static const endFlag = ObjectFraming.endFlag;
  static const int maximumPacketBytes = 512;

  /// Returns the largest complete domain packet that fits in one Object.
  ///
  /// The first fragment carries a four-byte length/flags header. Keeping the
  /// Store packet below this boundary avoids turning one ATT-sized packet into
  /// two radio writes on a high-MTU shared session.
  static int maximumSingleObjectPacketBytes({required int maximumBodyBytes}) {
    if (maximumBodyBytes < ObjectFraming.beginHeaderBytes + 1) {
      throw ArgumentError.value(maximumBodyBytes, 'maximumBodyBytes');
    }
    return maximumBodyBytes - ObjectFraming.beginHeaderBytes;
  }

  static List<Uint8List> encodePacket(
    Uint8List packet, {
    required int maximumBodyBytes,
  }) => ObjectFraming.encode(
    packet,
    maximumBodyBytes: maximumBodyBytes,
    minimumBytes: 1,
    maximumBytes: maximumPacketBytes,
  );
}

final class ConnectionLitchcraftAssembler {
  final _assembler = ObjectAssembler(
    minimumBytes: 1,
    maximumBytes: ConnectionLitchcraftCodec.maximumPacketBytes,
    // Priority Cancel can replace an incomplete response.
    replaceIncomplete: true,
  );

  void clear() => _assembler.clear();
  Uint8List? accept(Uint8List fragment) => _assembler.accept(fragment);
}
