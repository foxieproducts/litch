import 'dart:typed_data';

import '../controllers/game_resume_controller.dart';
import '../models/game_archive.dart';
import '../models/game_resume_position.dart';
import 'game_history_protocol.dart';

class GameResumeProtocol {
  static const objectOpcode = 0x46;
  static const orderedOpcode = 29;
  static const stateCode = 47;

  /// Op0 flag 4 is independent of automatic placement (flag 1) and
  /// occupied New game (flag 2). Older boards reject this read-only probe.
  static Uint8List probeGuidedCraftClear() =>
      Uint8List.fromList([0, 0, 0, 0, 0, 4]);

  static Uint8List prepare({
    required GameResumePosition target,
    required GameArchive current,
    required int requestId,
  }) {
    current.validate();
    final identity = current.boardGameId;
    if (current.origin != GameArchiveOrigin.board ||
        identity == null ||
        !RegExp(r'^[0-9a-f]{32}$').hasMatch(identity) ||
        current.lineRevision <= 0 ||
        requestId <= 0 ||
        requestId > 0xffffffff) {
      throw const FormatException(
        'Resume requires current archived board authority.',
      );
    }
    final bytes = Uint8List(85);
    final data = ByteData.sublistView(bytes);
    bytes[0] = 1;
    bytes[1] = target.variant == GameVariant.classic ? 1 : 2;
    // New continuation explicitly starts without a clock. No historic balances,
    // repetition history or Undo prefix are inferred from a position snapshot.
    bytes[2] = 0;
    data.setUint32(3, requestId, Endian.little);
    for (var i = 0; i < 16; i++) {
      bytes[7 + i] = int.parse(identity.substring(i * 2, i * 2 + 2), radix: 16);
    }
    data.setUint64(23, current.lineRevision, Endian.little);
    data.setUint16(31, target.source?.sourcePly ?? 0, Endian.little);
    bytes.setRange(
      33,
      76,
      GameHistoryCodec.encodePosition(target.position, target.variant),
    );
    return bytes;
  }

  static List<Uint8List> fragments(Uint8List payload, int maximumBody) {
    if (payload.length != 85 || maximumBody < 5) {
      throw const FormatException('Invalid resume envelope.');
    }
    final records = <Uint8List>[];
    var offset = 0;
    while (offset < payload.length) {
      final first = offset == 0;
      final header = first ? 4 : 2;
      final count = (payload.length - offset).clamp(1, maximumBody - header);
      final last = offset + count == payload.length;
      records.add(
        Uint8List.fromList([
          1,
          (first ? 1 : 0) | (last ? 2 : 0),
          if (first) ...[payload.length, 0],
          ...payload.sublist(offset, offset + count),
        ]),
      );
      offset += count;
    }
    return records;
  }

  static Uint8List command(
    int requestId,
    int operation, {
    bool confirmed = false,
    bool automatic = false,
    bool allowOccupied = false,
  }) {
    if (operation < 0 ||
        operation > 7 ||
        requestId < 0 ||
        requestId > 0xffffffff ||
        (operation == 0) != (requestId == 0) ||
        (confirmed && operation != 7) ||
        (allowOccupied && (automatic || (operation != 0 && operation != 7))) ||
        (automatic && operation != 0 && operation != 1)) {
      throw const FormatException('Invalid resume command.');
    }
    final bytes = Uint8List(6);
    ByteData.sublistView(bytes).setUint32(0, requestId, Endian.little);
    bytes[4] = operation;
    bytes[5] = automatic || operation == 2 || operation == 6 || (operation == 7 && confirmed)
        ? 1
        : 0;
    if (allowOccupied) bytes[5] |= 2;
    return bytes;
  }

  static GameResumeBoardState? decode(
    Uint8List body, {
    int connectionEpoch = 0,
    int revision = 0,
    bool supportsAutomaticPlacement = false,
  }) {
    if (body.length != 10 ||
        body[4] > 6 ||
        body[5] > 8 ||
        (body[6] & ~31) != 0 ||
        body[7] > 2) {
      return null;
    }
    final data = ByteData.sublistView(body);
    final id = data.getUint32(0, Endian.little);
    if (body[4] != 0 && id == 0) return null;
    return GameResumeBoardState(
      phase: [
        GameResumePhase.idle,
        GameResumePhase.prepared,
        GameResumePhase.setup,
        GameResumePhase.committed,
        GameResumePhase.reconcile,
        GameResumePhase.craft,
        GameResumePhase.saving,
      ][body[4]],
      requestId: id,
      connectionEpoch: connectionEpoch,
      revision: revision,
      reason: body[5],
      occupancyMatches: (body[6] & 1) != 0,
      automaticPlacement: supportsAutomaticPlacement &&
          (body[4] != 2 || (body[6] & 2) == 0),
      suspended: (body[6] & 16) != 0 || body[4] == 5,
    );
  }
}
