// SPDX-License-Identifier: MPL-2.0
// Copyright (c) Foxie Products, LLC

import 'dart:convert';

/// Accumulate complete console records across notifications. Capacity counts
/// bytes. A long record is discarded in full until the next line boundary.
final class ConsoleLineDecoder {
  ConsoleLineDecoder({required this.maximumBytes}) {
    if (maximumBytes < 1) throw ArgumentError.value(maximumBytes);
  }

  final int maximumBytes;
  final List<int> _bytes = [];
  bool _overflow = false;
  bool _carriageReturn = false;

  bool startsWithAscii(String prefix) {
    if (_overflow || prefix.length > _bytes.length) return false;
    for (var i = 0; i < prefix.length; ++i) {
      if (_bytes[i] != prefix.codeUnitAt(i)) return false;
    }
    return true;
  }

  void clear() {
    _bytes.clear();
    _overflow = false;
    _carriageReturn = false;
  }

  void add(List<int> packet, void Function(String) onLine) {
    for (final byte in packet) {
      final code = byte & 0xff;
      // CRLF is one terminator. A bare CR starts a replacement line.
      if (_carriageReturn && code != 10) clear();
      if (code == 13) {
        _carriageReturn = true;
      } else if (code == 10) {
        final line = _overflow ? '' : utf8.decode(_bytes, allowMalformed: true);
        clear();
        if (line.trim().isNotEmpty) onLine(line);
      } else if (code == 8 || code == 127) {
        if (!_overflow && _bytes.isNotEmpty) _bytes.removeLast();
      } else if (!_overflow && (code >= 32 || code == 9)) {
        if (_bytes.length == maximumBytes) {
          _bytes.clear();
          _overflow = true;
        } else {
          _bytes.add(code);
        }
      }
    }
  }
}

/// A bounded log of typed actions. Products select the allowed fields and
/// which outcomes may still be updated. Retired sequences cannot be revived.
final class ActionHistory<T> {
  ActionHistory({required this.limit, required this.clock}) {
    if (limit < 1) throw ArgumentError.value(limit);
  }

  final int limit;
  final int Function() clock;
  final Map<int, T> _rows = {};
  int _sequence = 0;
  int _omitted = 0;
  int get omitted => _omitted;
  List<T> get actions => List.unmodifiable(_rows.values);

  int begin(T Function(int sequence, int now) create) {
    final sequence = ++_sequence;
    final row = create(sequence, clock());
    if (_rows.length == limit) {
      _rows.remove(_rows.keys.first);
      ++_omitted;
    }
    _rows[sequence] = row;
    return sequence;
  }

  void finish(
    int sequence,
    bool Function(T) pending,
    T Function(T, int) settle,
  ) {
    final row = _rows[sequence];
    if (row == null || !pending(row)) return;
    _rows[sequence] = settle(row, clock());
  }
}

/// Fixed counters since the owning BLE service was constructed.
class SettingReadDiagnosticsSnapshot {
  const SettingReadDiagnosticsSnapshot({
    this.operations = 0,
    this.directAttempts = 0,
    this.fallbackEntries = 0,
    this.retryAttempts = 0,
    this.directSuperseded = 0,
    this.succeeded = 0,
    this.recovered = 0,
    this.exhausted = 0,
    this.cancelled = 0,
    this.unknown = 0,
    this.totalDurationMs = 0,
    this.maxDurationMs = 0,
    this.saturated = false,
  });

  final int operations;
  final int directAttempts;
  final int fallbackEntries;
  final int retryAttempts;
  final int directSuperseded;
  final int succeeded;
  final int recovered;
  final int exhausted;
  final int cancelled;
  final int unknown;
  final int totalDurationMs;
  final int maxDurationMs;
  final bool saturated;

  int get completed => succeeded + recovered + exhausted + cancelled + unknown;
  int get pending => (operations - completed).clamp(0, 0xffffffff).toInt();
}

enum SettingReadOutcome { succeeded, recovered, exhausted, cancelled, unknown }

/// Measurement only; the BLE service remains the operation/lifecycle owner.
class SettingReadDiagnostics {
  static const int _maximum = 0xffffffff;
  int _operations = 0;
  int _directAttempts = 0;
  int _fallbackEntries = 0;
  int _retryAttempts = 0;
  int _directSuperseded = 0;
  final List<int> _outcomes = List<int>.filled(
    SettingReadOutcome.values.length,
    0,
  );
  int _totalDurationMs = 0;
  int _maxDurationMs = 0;
  bool _saturated = false;

  int _add(int current, int amount) {
    final total = current + amount;
    if (total > _maximum) {
      _saturated = true;
      return _maximum;
    }
    return total;
  }

  void started() => _operations = _add(_operations, 1);
  void directAttempted() => _directAttempts = _add(_directAttempts, 1);
  void directSuperseded() => _directSuperseded = _add(_directSuperseded, 1);

  void fallbackEntered({required bool retry}) {
    _fallbackEntries = _add(_fallbackEntries, 1);
    if (retry) _retryAttempts = _add(_retryAttempts, 1);
  }

  void completed(SettingReadOutcome outcome, Duration elapsed) {
    _outcomes[outcome.index] = _add(_outcomes[outcome.index], 1);
    final ms = elapsed.inMilliseconds.clamp(0, _maximum).toInt();
    if (elapsed.inMilliseconds > _maximum) _saturated = true;
    _totalDurationMs = _add(_totalDurationMs, ms);
    if (ms > _maxDurationMs) _maxDurationMs = ms;
  }

  SettingReadDiagnosticsSnapshot get snapshot => SettingReadDiagnosticsSnapshot(
    operations: _operations,
    directAttempts: _directAttempts,
    fallbackEntries: _fallbackEntries,
    retryAttempts: _retryAttempts,
    directSuperseded: _directSuperseded,
    succeeded: _outcomes[SettingReadOutcome.succeeded.index],
    recovered: _outcomes[SettingReadOutcome.recovered.index],
    exhausted: _outcomes[SettingReadOutcome.exhausted.index],
    cancelled: _outcomes[SettingReadOutcome.cancelled.index],
    unknown: _outcomes[SettingReadOutcome.unknown.index],
    totalDurationMs: _totalDurationMs,
    maxDurationMs: _maxDurationMs,
    saturated: _saturated,
  );
}

/// Local lifecycle records, separate from raw console text. Consumers own
/// the sensitive key list, queue depth, segment rotation and file access.
final class TraceCodec {
  TraceCodec({
    required this.schema,
    required this.maxRecordBytes,
    required Set<String> forbiddenKeyParts,
  }) : _forbiddenKeyParts = Set.unmodifiable(forbiddenKeyParts) {
    if (maxRecordBytes < 1) throw ArgumentError.value(maxRecordBytes);
  }
  final int schema, maxRecordBytes;
  final Set<String> _forbiddenKeyParts;
  static final RegExp _safeName = RegExp(r'^[a-z][a-z0-9_.]{0,63}$');
  static final RegExp _safeToken = RegExp(r'^[A-Za-z0-9_.:-]{0,64}$');
  static const Set<String> _reservedKeys = <String>{
    'schema',
    'type',
    'event',
    'ts',
    'mono_ms',
    'seq',
  };

  bool accepts(String event) => _safeName.hasMatch(event);

  String? encode(
    String event,
    Map<String, Object?> fields, {
    required DateTime timestamp,
    required int monotonicMs,
    required int sequence,
  }) {
    if (!accepts(event)) return null;
    final base = <String, Object?>{
      'schema': schema,
      'type': 'app_trace',
      'event': event,
      'ts': timestamp.toUtc().toIso8601String(),
      'mono_ms': monotonicMs,
      'seq': sequence,
    };
    var line = '${jsonEncode({...base, ..._sanitize(fields)})}\n';
    if (utf8.encode(line).length <= maxRecordBytes) return line;
    base['fields_omitted'] = true;
    line = '${jsonEncode(base)}\n';
    return utf8.encode(line).length <= maxRecordBytes ? line : null;
  }

  Map<String, Object?> _sanitize(Map<String, Object?> fields) {
    final Map<String, Object?> result = <String, Object?>{};
    for (final MapEntry<String, Object?> entry in fields.entries.take(16)) {
      final String key = entry.key;
      if (!_safeName.hasMatch(key) ||
          _reservedKeys.contains(key) ||
          _forbiddenKeyParts.any(key.contains)) {
        continue;
      }
      final Object? value = entry.value;
      if (value == null || value is bool || value is int) {
        result[key] = value;
      } else if (value is double && value.isFinite) {
        result[key] = value;
      } else if (value is String) {
        result[key] = _safeToken.hasMatch(value) ? value : 'redacted';
      }
    }
    return result;
  }
}

/// Accumulate bounded segments from the product store. Ignore corrupt or
/// out-of-window rows and keep the newest whole lines within the byte budget.
final class TraceWindow {
  TraceWindow({
    required this.schema,
    required this.start,
    required this.end,
    required this.maximumBytes,
  });
  final int schema, maximumBytes;
  final DateTime start, end;
  final List<_SnapshotLine> _rows = [];

  void add(Iterable<String> lines) {
    for (final String line in lines) {
      if (line.isEmpty) continue;
      try {
        final Object? decoded = jsonDecode(line);
        if (decoded is! Map<String, Object?> ||
            decoded['type'] != 'app_trace' ||
            decoded['schema'] != schema) {
          continue;
        }
        final DateTime? timestamp = DateTime.tryParse(
          decoded['ts']?.toString() ?? '',
        )?.toUtc();
        if (timestamp == null ||
            timestamp.isBefore(start) ||
            timestamp.isAfter(end)) {
          continue;
        }
        _rows.add(_SnapshotLine(timestamp, _rows.length, jsonEncode(decoded)));
      } catch (_) {
        // A crash-truncated or corrupt record does not hide valid peers.
      }
    }
  }

  String jsonLines() {
    _rows.sort((a, b) {
      final time = a.timestamp.compareTo(b.timestamp);
      return time != 0 ? time : a.order.compareTo(b.order);
    });
    var remaining = maximumBytes;
    final selected = <String>[];
    for (final row in _rows.reversed) {
      final line = '${row.json}\n';
      final size = utf8.encode(line).length;
      if (size > remaining) break;
      selected.add(line);
      remaining -= size;
    }
    return selected.reversed.join();
  }
}

final class _SnapshotLine {
  const _SnapshotLine(this.timestamp, this.order, this.json);

  final DateTime timestamp;
  final int order;
  final String json;
}
