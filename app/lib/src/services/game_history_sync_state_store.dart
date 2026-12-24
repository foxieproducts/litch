import 'dart:convert';
import 'dart:io';

import '../cortex/storage_io.dart';
import 'game_history_protocol.dart';

const int gameHistorySyncStateSchemaVersion = 1;
const int _maximumSyncStateBytes = 1024;

class GameHistorySyncCursor {
  const GameHistorySyncCursor({
    required this.journalId,
    required this.durableAck,
    this.lastCommit,
    this.lastSegmentSha256,
  });

  final String journalId;
  final int durableAck;
  final GameHistoryCommitPayload? lastCommit;
  final String? lastSegmentSha256;

  void validate() {
    if (!RegExp(r'^[0-9a-f]{16}$').hasMatch(journalId) ||
        journalId == '0000000000000000') {
      throw const FormatException(
        'Game-history journal identity must be eight-byte lowercase hex.',
      );
    }
    if (durableAck < 0 || durableAck > 0xffffffff) {
      throw const FormatException(
        'Game-history durable acknowledgement is out of range.',
      );
    }
    if ((lastCommit == null) != (lastSegmentSha256 == null) ||
        lastSegmentSha256 != null &&
            !RegExp(r'^[0-9a-f]{64}$').hasMatch(lastSegmentSha256!)) {
      throw const FormatException('Invalid history receipt fingerprint.');
    }
    final GameHistoryCommitPayload? receipt = lastCommit;
    if (receipt != null) {
      receipt.encode();
      if (receipt.lastOutboxSequence != durableAck) {
        throw const FormatException(
          'History receipt does not match its cursor.',
        );
      }
    }
  }

  Map<String, Object> toJson() {
    validate();
    return <String, Object>{
      'schemaVersion': gameHistorySyncStateSchemaVersion,
      'journalId': journalId,
      'durableAck': durableAck,
      'lastSegmentSha256': ?lastSegmentSha256,
      if (lastCommit case final GameHistoryCommitPayload receipt)
        'lastCommit': <String, int>{
          'firstOutboxSequence': receipt.firstOutboxSequence,
          'lastOutboxSequence': receipt.lastOutboxSequence,
          'crc32': receipt.crc32,
        },
    };
  }

  factory GameHistorySyncCursor.fromJson(Map<String, Object?> json) {
    if (json['schemaVersion'] != gameHistorySyncStateSchemaVersion ||
        json['journalId'] is! String ||
        json['durableAck'] is! int) {
      throw const FormatException('Invalid game-history sync state.');
    }
    final Object? digest = json['lastSegmentSha256'];
    if (json.containsKey('lastSegmentSha256') && digest is! String) {
      throw const FormatException('Invalid history receipt fingerprint.');
    }
    GameHistoryCommitPayload? receipt;
    if (json.containsKey('lastCommit')) {
      final Object? raw = json['lastCommit'];
      if (raw is! Map<String, Object?> ||
          raw['firstOutboxSequence'] is! int ||
          raw['lastOutboxSequence'] is! int ||
          raw['crc32'] is! int) {
        throw const FormatException('Invalid history commit receipt.');
      }
      receipt = GameHistoryCommitPayload(
        firstOutboxSequence: raw['firstOutboxSequence']! as int,
        lastOutboxSequence: raw['lastOutboxSequence']! as int,
        crc32: raw['crc32']! as int,
      );
    }
    final GameHistorySyncCursor cursor = GameHistorySyncCursor(
      journalId: json['journalId']! as String,
      durableAck: json['durableAck']! as int,
      lastCommit: receipt,
      lastSegmentSha256: digest as String?,
    );
    cursor.validate();
    return cursor;
  }
}

class GameHistorySyncStateRead {
  const GameHistorySyncStateRead({this.cursor, this.recovered = false});

  final GameHistorySyncCursor? cursor;
  final bool recovered;
}

class GameHistorySyncStateStore {
  const GameHistorySyncStateStore(this.directory);

  final Directory directory;

  Future<GameHistorySyncStateRead> load(String boardIdentity) async {
    _validateBoardIdentity(boardIdentity);
    if (!await directory.exists()) {
      return const GameHistorySyncStateRead();
    }

    final current = _currentFile(boardIdentity);
    final record = await readFirstValid([
      current,
      _previousFile(boardIdentity),
    ], _read);
    return GameHistorySyncStateRead(
      cursor: record?.value,
      recovered: record != null && record.source.path != current.path,
    );
  }

  Future<void> save(String boardIdentity, GameHistorySyncCursor cursor) async {
    _validateBoardIdentity(boardIdentity);
    cursor.validate();
    final GameHistorySyncStateRead existing = await load(boardIdentity);
    final GameHistorySyncCursor? prior = existing.cursor;
    if (prior != null &&
        prior.journalId == cursor.journalId &&
        cursor.durableAck < prior.durableAck) {
      throw const FormatException(
        'Game-history durable acknowledgement cannot move backward.',
      );
    }

    await directory.create(recursive: true);
    final File target = _currentFile(boardIdentity);
    final File previous = _previousFile(boardIdentity);
    final String encoded = '${jsonEncode(cursor.toJson())}\n';
    if (utf8.encode(encoded).length > _maximumSyncStateBytes) {
      throw const FileSystemException('Game-history sync state is too large.');
    }

    await StagedFile(
      target,
    ).replace(utf8.encode(encoded), previous: previous, validate: _read);
  }

  Future<void> clear(String boardIdentity) async {
    _validateBoardIdentity(boardIdentity);
    final current = _currentFile(boardIdentity);
    final previous = _previousFile(boardIdentity);
    for (final file in [
      current,
      StagedFile(current).temporary,
      previous,
      StagedFile(previous).temporary,
    ]) {
      await removeFile(file);
    }
  }

  Future<GameHistorySyncCursor> _read(File file) async {
    final decoded = await readJsonObject(file, _maximumSyncStateBytes);
    return GameHistorySyncCursor.fromJson(decoded);
  }

  File _currentFile(String boardIdentity) {
    return File('${directory.path}/history-sync-$boardIdentity.json');
  }

  File _previousFile(String boardIdentity) {
    return File('${_currentFile(boardIdentity).path}.previous');
  }
}

void _validateBoardIdentity(String value) {
  if (value.length > 80 || !RegExp(r'^[a-z0-9][a-z0-9._-]*$').hasMatch(value)) {
    throw const FormatException('Invalid paired-board identity.');
  }
}
