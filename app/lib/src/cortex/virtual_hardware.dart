// SPDX-License-Identifier: MPL-2.0
// Copyright (c) Foxie Products, LLC

import 'dart:async';
import 'dart:convert';
import 'dart:io';

/// Owns a host firmware process speaking one JSON request or response per
/// line. Each request receives a unique id. Product payloads stay opaque.
class VirtualDeviceProcess {
  // The same wrapper accepts a controlled OS child for failure-path tests.
  VirtualDeviceProcess.fromProcess(
    this._process, {
    this.label = 'VirtualDevice',
    Duration requestTimeout = const Duration(seconds: 15),
    Duration shutdownTimeout = const Duration(seconds: 10),
    Duration terminateTimeout = const Duration(seconds: 1),
  }) : _requestTimeout = requestTimeout,
       _shutdownTimeout = shutdownTimeout,
       _terminateTimeout = terminateTimeout {
    _process.stdout
        .transform(utf8.decoder)
        .transform(const LineSplitter())
        .map((line) {
          final response = jsonDecode(line) as Map<String, dynamic>;
          if (response['id'] is! int)
            throw const FormatException('Missing reply id');
          return response;
        })
        .listen(
          (response) {
            _requests.remove(response['id'])?.complete(response);
          },
          onError: _fail,
          onDone: () => _fail(StateError('$label stdout closed')),
        );
    // Observe asynchronous pipe failures before a later request writes again.
    unawaited(_process.stdin.done.then<void>((_) {}, onError: _fail));
    _process.stderr.transform(utf8.decoder).listen((String chunk) {
      stderr.write(chunk);
    });
  }

  final String label;
  final Process _process;
  final Duration _requestTimeout;
  final Duration _shutdownTimeout;
  final Duration _terminateTimeout;
  final Map<int, Completer<Map<String, dynamic>>> _requests = {};
  int _nextId = 1;
  Future<void>? _closing;
  Object? _failure;

  int get pendingRequestCount => _requests.length;
  Future<int> get exitCode => _process.exitCode;

  static Future<VirtualDeviceProcess> start(
    String executable, {
    List<String> arguments = const [],
    Map<String, String>? environment,
    String label = 'VirtualDevice',
  }) async {
    final working = await Directory.systemTemp.createTemp('cortex-device-');
    try {
      final process = await Process.start(
        File(executable).absolute.path,
        arguments,
        environment: environment,
        workingDirectory: working.path,
      );
      return VirtualDeviceProcess.fromProcess(process, label: label)
        .._working = working;
    } catch (_) {
      await working.delete(recursive: true);
      rethrow;
    }
  }

  Directory? _working;

  Future<Map<String, dynamic>> request(Map<String, Object?> operation) async {
    if (_closing != null) throw StateError('$label is closing');
    if (_failure != null) throw _failure!;
    final int id = _nextId++;
    final completer = Completer<Map<String, dynamic>>();
    _requests[id] = completer;
    try {
      _process.stdin.writeln(
        jsonEncode(<String, Object?>{...operation, 'id': id}),
      );
      final response = await completer.future.timeout(_requestTimeout);
      if (response['ok'] != true) {
        throw StateError(
          '$label ${operation['op']} '
          'channel=${operation['channel']} bytes=${operation['bytes'] is List ? (operation['bytes'] as List).length : null} '
          'failed: ${response['error']}',
        );
      }
      return response;
    } finally {
      _requests.remove(id);
    }
  }

  void _fail(Object error) {
    _failure ??= error;
    for (final request in _requests.values) {
      request.completeError(error);
    }
    _requests.clear();
  }

  Future<void> close() => _closing ??= _close().whenComplete(() async {
    final working = _working;
    if (working != null) await working.delete(recursive: true);
  });

  Future<void> _close() async {
    _fail(StateError('$label is closing'));
    try {
      await _process.stdin.close().timeout(_shutdownTimeout);
    } finally {
      // Reap even when closing stdin fails. SIGTERM gets one bounded grace
      // period; an unresponsive child is killed and awaited, never abandoned.
      try {
        final int exit = await _process.exitCode.timeout(_shutdownTimeout);
        if (exit != 0) throw StateError('$label exited $exit');
      } on TimeoutException {
        _process.kill();
        try {
          await _process.exitCode.timeout(_terminateTimeout);
        } on TimeoutException {
          _process.kill(ProcessSignal.sigkill);
          await _process.exitCode;
        }
        throw TimeoutException(
          '$label shutdown timed out; child reaped',
          _shutdownTimeout,
        );
      }
    }
  }
}

/// Keeps the SDK callback address so a test can deliberately deliver an old
/// callback after cancellation. Ordinary delivery still uses the real Stream.
class VirtualNotificationPipe extends Stream<List<int>> {
  VirtualNotificationPipe(this.onCancel) {
    _controller = StreamController<List<int>>(sync: true, onCancel: onCancel);
  }
  final void Function() onCancel;
  late final StreamController<List<int>> _controller;
  void Function(List<int>)? _callback;

  @override
  StreamSubscription<List<int>> listen(
    void Function(List<int>)? onData, {
    Function? onError,
    void Function()? onDone,
    bool? cancelOnError,
  }) {
    _callback = onData;
    return _controller.stream.listen(
      onData,
      onError: onError,
      onDone: onDone,
      cancelOnError: cancelOnError,
    );
  }

  void deliver(List<int> bytes, {bool lateCallback = false}) {
    if (lateCallback) {
      _callback?.call(bytes);
    } else {
      _controller.add(bytes);
    }
  }

  void fail() => _controller.addError(StateError('scheduled SDK stream loss'));
  Future<void> close() => _controller.close();
}
