import 'dart:async';
import 'dart:typed_data';

import 'package:flutter_test/flutter_test.dart';
import 'package:litch_mobile/src/services/connected_engine_provider.dart';
import 'package:litch_mobile/src/services/connected_engine_responder.dart';

final class _Search implements ProgressiveConnectedEngineSearch {
  final completion = Completer<ConnectedEngineResult?>();
  final roots = StreamController<ConnectedEngineResult>.broadcast(sync: true);
  @override
  Stream<ConnectedEngineResult> get refinements => roots.stream;
  int cancellations = 0;
  @override
  Future<ConnectedEngineResult?> get result => completion.future;
  @override
  void cancel() => cancellations++;
}

final class _Provider implements ProgressiveConnectedEngineProvider {
  @override
  bool isAvailable = true;
  @override
  bool supportsProgressive = true;
  final requests = <ConnectedEngineRequest>[];
  final searches = <_Search>[];
  @override
  ConnectedEngineSearch start(ConnectedEngineRequest request) {
    requests.add(request);
    final search = _Search();
    searches.add(search);
    return search;
  }
}

Uint8List _request(
  int id, {
  int budgetMs = 500,
  int version = 1,
  int purpose = 1,
  int maxNodes = 500000,
}) {
  const fen = '4k3/8/8/8/8/8/4P3/4K3 w - - 0 1';
  final bytes = Uint8List(31 + fen.length);
  bytes.setAll(0, [version, 1, 0, 0, 0, 0, purpose, 0, 11, 11, 1, 255]);
  final data = ByteData.sublistView(bytes);
  data.setUint32(2, id, Endian.little);
  data.setUint16(12, budgetMs, Endian.little);
  data.setUint16(14, version == 1 ? budgetMs : 0, Endian.little);
  data.setUint32(16, maxNodes, Endian.little);
  bytes[20] = 16;
  data.setUint16(21, 64, Endian.little);
  data.setUint32(25, 0xffffffff, Endian.little);
  bytes[30] = fen.length;
  bytes.setAll(31, fen.codeUnits);
  return bytes;
}

Uint8List _cancel(int id, {int version = 1}) {
  final bytes = Uint8List.fromList([version, 2, 0, 0, 0, 0]);
  ByteData.sublistView(bytes).setUint32(2, id, Endian.little);
  return bytes;
}

Uint8List _position(int id, {int purpose = 1}) {
  final bytes = _request(id, budgetMs: 5000, version: 2, purpose: purpose)
    ..[1] = 3
    ..[10] = 0;
  final data = ByteData.sublistView(bytes);
  data.setUint16(14, 250, Endian.little);
  data.setUint32(16, 0, Endian.little);
  bytes[20] = 0;
  data.setUint16(21, 0, Endian.little);
  return bytes;
}

void main() {
  testWidgets(
    'a granted standing context starts once before any Hint request',
    (tester) async {
      final provider = _Provider();
      final subscription = Completer<bool?>();
      final replies = <Uint8List>[];
      final events = <String>[];
      final responder = ConnectedEngineResponder(
        provider: provider,
        isCurrent: () => true,
        onSearchEvent: (event, id, _) => events.add('$event/$id'),
        submit: (body, canIssue) async {
          if (!canIssue()) return null;
          replies.add(body);
          return body[1] == 8 ? subscription.future : true;
        },
      );
      responder.accept(_position(99));
      responder.setProgressiveCapability(true);
      responder.setAvailable(true);
      expect(replies.single, [1, 8]);
      responder.accept(_position(4));
      responder.accept(_cancel(4, version: 2));
      responder.accept(_position(4));
      responder.accept(_position(5));
      responder.accept(_position(6, purpose: 3));
      expect(provider.requests, isEmpty);
      subscription.complete(true);
      await tester.pump();
      expect(provider.requests.single.requestId, 6);
      expect(provider.requests.single.isPositionContext, isTrue);
      expect(provider.requests.single.purpose, ConnectedEnginePurpose.coaching);
      responder.accept(_position(6));
      final search = provider.searches.single;
      search.roots.add(const ConnectedEngineResult(from: 52, to: 36));
      await tester.pump();
      search.completion.complete(const ConnectedEngineResult(from: 52, to: 36));
      await tester.pump();
      expect(replies.map((p) => p[1]), [8, 5, 6]);
      expect(replies.skip(1).map((p) => p[2]), [6, 6]);
      expect(events, ['position_context/6', 'start/6', 'first/6', 'final/6']);
      responder.close();
    },
  );

  testWidgets(
    'refused subscription preserves progressive requests and ignores ungranted contexts',
    (tester) async {
      final provider = _Provider();
      final subscription = Completer<bool?>();
      final actions = <int>[];
      final responder = ConnectedEngineResponder(
        provider: provider,
        isCurrent: () => true,
        submit: (body, canIssue) async {
          if (!canIssue()) return null;
          actions.add(body[1]);
          return body[1] == 8 ? subscription.future : true;
        },
      );
      responder.setProgressiveCapability(true);
      responder.setAvailable(true);
      responder.accept(_position(99));
      subscription.complete(false);
      await tester.pump();
      expect(actions, [8, 4]);
      responder.accept(_position(100));
      expect(provider.requests, isEmpty);
      responder.accept(_request(1, version: 2));
      expect(provider.requests.single.isPositionContext, isFalse);
      provider.searches.single.completion.complete(
        const ConnectedEngineResult(from: 52, to: 36),
      );
      await tester.pump();
      responder.setAvailable(false);
      await tester.pump();
      responder.setAvailable(true);
      await tester.pump();
      expect(actions, [8, 4, 6, 0, 4]);
      responder.close();
    },
  );

  testWidgets(
    'iOS refreshes one standing offer only for missed or cancelled work',
    (tester) async {
      final provider = _Provider();
      final actions = <int>[];
      final declines = <int>[];
      var foreground = true;
      final responder = ConnectedEngineResponder(
        provider: provider,
        isCurrent: () => true,
        submit: (body, canIssue) async {
          if (!foreground || !canIssue()) return null;
          actions.add(body[1]);
          if (body[1] == 3) {
            final id = ByteData.sublistView(body).getUint32(2, Endian.little);
            declines.add(id);
            return id != 2; // One expired ID and one still-active ID.
          }
          return true;
        },
      );
      Future<void> setForeground(bool active) async {
        foreground = active;
        responder.setAvailable(active, foreground: active);
        await tester.pump();
      }

      responder.setProgressiveCapability(true);
      await setForeground(true);
      await setForeground(false);
      await setForeground(true);
      expect(actions, [8]);
      await setForeground(false);
      responder.accept(_position(1));
      responder.accept(_position(2));
      await tester.pump();
      expect(actions, [8]);
      expect(provider.searches, isEmpty);
      await setForeground(true);
      expect(actions, [8, 3, 8]);
      expect(declines, [2]);
      responder.accept(_position(2));
      expect(provider.searches, isEmpty);
      responder.accept(_position(3));
      final retired = provider.searches.single;
      await setForeground(false);
      expect(retired.cancellations, 1);
      retired.completion.complete(
        const ConnectedEngineResult(from: 52, to: 36),
      );
      await setForeground(true);
      expect(actions, [8, 3, 8, 3, 8]);
      expect(declines, [2, 3]);
      responder.accept(_position(3));
      responder.accept(_position(4));
      expect(provider.requests.map((r) => r.requestId), [3, 4]);
      provider.searches.last.completion.complete(
        const ConnectedEngineResult(from: 51, to: 35),
      );
      await tester.pump();
      expect(actions, [8, 3, 8, 3, 8, 6]);
      await setForeground(false);
      responder.accept(_position(5));
      responder.accept(_cancel(5, version: 2));
      await setForeground(true);
      expect(actions, [8, 3, 8, 3, 8, 6, 8]);
      expect(declines, [2, 3]);
      responder.close();
    },
  );

  testWidgets('retired queued Ready does not poison a resumed provider', (
    tester,
  ) async {
    final provider = _Provider();
    final firstReady = Completer<bool?>();
    final writes = <List<int>>[];
    bool Function()? firstCanIssue;
    final responder = ConnectedEngineResponder(
      provider: provider,
      isCurrent: () => true,
      submit: (body, canIssue) async {
        writes.add(body.toList());
        if (writes.length == 1) {
          firstCanIssue = canIssue;
          return firstReady.future;
        }
        return canIssue();
      },
    );
    responder.setAvailable(true);
    responder.setAvailable(false);
    expect(firstCanIssue!(), isFalse);
    responder.setAvailable(true);
    firstReady.complete(null);
    await tester.pump();
    expect(writes, [
      [1, 1],
      [1, 1],
    ]);
    responder.accept(_request(1));
    expect(provider.requests, hasLength(1));
    responder.close();
    provider.searches.single.completion.complete(null);
    await tester.pump();
  });

  testWidgets('unsupported offer is optional and tried once per session', (
    tester,
  ) async {
    final provider = _Provider();
    final writes = <List<int>>[];
    final rejected = Completer<bool>();
    final responder = ConnectedEngineResponder(
      provider: provider,
      isCurrent: () => true,
      submit: (body, canIssue) async {
        if (!canIssue()) return false;
        writes.add(body.toList());
        return rejected.future;
      },
    );
    responder.setAvailable(true);
    responder.setAvailable(false);
    responder.setAvailable(true);
    rejected.complete(false);
    await tester.pump();
    responder.setAvailable(false);
    responder.setAvailable(true);
    await tester.pump();
    expect(writes, [
      [1, 1],
    ]);
    expect(provider.requests, isEmpty);
    responder.close();
  });

  testWidgets('only board requests start work and results echo their ID', (
    tester,
  ) async {
    final provider = _Provider();
    final writes = <List<int>>[];
    final responder = ConnectedEngineResponder(
      provider: provider,
      isCurrent: () => true,
      submit: (body, canIssue) async {
        if (!canIssue()) return false;
        writes.add(body.toList());
        return true;
      },
    );
    responder.setAvailable(true);
    await tester.pump();
    expect(provider.requests, isEmpty);
    responder.accept(_request(0x12345678));
    responder.accept(_request(0x12345678));
    expect(provider.requests, hasLength(1));
    expect(provider.requests.single.maxNodes, 500000);
    expect(provider.requests.single.seed, 0xffffffff);
    provider.searches.single.completion.complete(
      const ConnectedEngineResult(from: 52, to: 36),
    );
    await tester.pump();
    expect(writes.last, [1, 2, 0x78, 0x56, 0x34, 0x12, 52, 36, 0, 255]);
    responder.close();
  });

  testWidgets('cancel fences late completion and does not overlap workers', (
    tester,
  ) async {
    final provider = _Provider();
    final writes = <List<int>>[];
    final responder = ConnectedEngineResponder(
      provider: provider,
      isCurrent: () => true,
      submit: (body, canIssue) async {
        if (!canIssue()) return false;
        writes.add(body.toList());
        return true;
      },
    );
    responder.setAvailable(true);
    await tester.pump();
    responder.accept(_request(1));
    responder.accept(_cancel(1));
    responder.accept(_request(2));
    await tester.pump();
    expect(provider.searches, hasLength(1));
    expect(provider.searches.single.cancellations, 1);
    expect(writes.last, [1, 3, 2, 0, 0, 0]);
    provider.searches.single.completion.complete(
      const ConnectedEngineResult(from: 52, to: 36),
    );
    await tester.pump();
    expect(writes.where((body) => body[1] == 2), isEmpty);
    responder.accept(_request(3));
    expect(provider.searches, hasLength(2));
    responder.close();
    provider.searches.last.completion.complete(null);
    await tester.pump();
  });

  testWidgets('withdrawing the provider fences a queued result', (
    tester,
  ) async {
    final provider = _Provider();
    final writes = <List<int>>[];
    final releaseResult = Completer<void>();
    final responder = ConnectedEngineResponder(
      provider: provider,
      isCurrent: () => true,
      submit: (body, canIssue) async {
        if (body[1] == 2) await releaseResult.future;
        if (!canIssue()) return false;
        writes.add(body.toList());
        return true;
      },
    );
    responder.setAvailable(true);
    await tester.pump();
    responder.accept(_request(1));
    provider.searches.single.completion.complete(
      const ConnectedEngineResult(from: 52, to: 36),
    );
    await tester.pump();
    responder.setAvailable(false);
    releaseResult.complete();
    await tester.pump();
    expect(writes, [
      [1, 1],
      [1, 0],
    ]);
    responder.setAvailable(true);
    await tester.pump();
    expect(writes.last, [1, 1]);
    responder.close();
  });

  testWidgets('resume keeps the offer if withdrawal never reached the board', (
    tester,
  ) async {
    final provider = _Provider();
    final writes = <List<int>>[];
    var foreground = true;
    final responder = ConnectedEngineResponder(
      provider: provider,
      isCurrent: () => true,
      submit: (body, canIssue) async {
        if (!foreground || !canIssue()) return null;
        writes.add(body.toList());
        return true;
      },
    );
    responder.setAvailable(true);
    await tester.pump();
    foreground = false;
    responder.setAvailable(false);
    await tester.pump();
    responder.accept(_request(1));
    await tester.pump();
    foreground = true;
    responder.setAvailable(true);
    await tester.pump();
    expect(writes, [
      [1, 1],
    ]);
    responder.accept(_request(1));
    expect(provider.searches, isEmpty);
    responder.accept(_request(2));
    expect(provider.searches, hasLength(1));
    provider.searches.single.completion.complete(
      const ConnectedEngineResult(from: 52, to: 36),
    );
    await tester.pump();
    expect(writes.last[1], 2);
    responder.close();
  });

  testWidgets('deadline cancels a stalled provider and declines once', (
    tester,
  ) async {
    final provider = _Provider();
    final writes = <List<int>>[];
    final responder = ConnectedEngineResponder(
      provider: provider,
      isCurrent: () => true,
      submit: (body, canIssue) async {
        if (!canIssue()) return false;
        writes.add(body.toList());
        return true;
      },
    );
    responder.setAvailable(true);
    await tester.pump();
    responder.accept(_request(1, budgetMs: 100));
    await tester.pump(const Duration(milliseconds: 201));
    expect(provider.searches.single.cancellations, 1);
    expect(writes.last, [1, 3, 1, 0, 0, 0]);
    provider.searches.single.completion.complete(
      const ConnectedEngineResult(from: 52, to: 36),
    );
    await tester.pump();
    expect(writes.where((body) => body[1] == 2), isEmpty);
    responder.close();
  });

  testWidgets('a timed-out Level 11 CPU search falls back to the board', (
    tester,
  ) async {
    final provider = _Provider();
    final writes = <Uint8List>[];
    final responder = ConnectedEngineResponder(
      provider: provider,
      isCurrent: () => true,
      submit: (body, canIssue) async {
        if (!canIssue()) return null;
        writes.add(body);
        return true;
      },
    );
    responder.setProgressiveCapability(true);
    responder.setAvailable(true);
    await tester.pump();
    responder.accept(
      _request(12, budgetMs: 250, version: 2, purpose: 2, maxNodes: 67759),
    );
    expect(provider.requests.single.maxNodes, 67759);
    expect(provider.requests.single.maxDepth, 16);
    provider.searches.single.completion.complete(null);
    await tester.pump();
    final declines = writes.where((body) => body[1] == 3).toList();
    expect(declines, hasLength(1));
    expect(
      ByteData.sublistView(declines.single).getUint32(2, Endian.little),
      12,
    );
    expect(writes.where((body) => body[1] == 2), isEmpty);
    responder.close();
  });

  testWidgets(
    'either capability order upgrades and a legacy result finishes first',
    (tester) async {
      for (final progressiveFirst in [true, false]) {
        final provider = _Provider();
        final actions = <int>[];
        final responder = ConnectedEngineResponder(
          provider: provider,
          isCurrent: () => true,
          submit: (body, canIssue) async {
            if (!canIssue()) return null;
            actions.add(body[1]);
            return true;
          },
        );
        if (progressiveFirst) responder.setProgressiveCapability(true);
        responder.setAvailable(true);
        await tester.pump();
        if (!progressiveFirst) {
          responder.accept(_request(1));
          responder.setProgressiveCapability(true);
          expect(actions, [1]);
          provider.searches.single.completion.complete(
            const ConnectedEngineResult(from: 52, to: 36),
          );
          await tester.pump();
        }
        expect(actions, progressiveFirst ? [8] : [1, 2, 8]);
        responder.accept(_request(2, version: 2, budgetMs: 250, purpose: 2));
        provider.searches.last.completion.complete(
          const ConnectedEngineResult(from: 52, to: 36),
        );
        await tester.pump();
        expect(actions.last, 2);
        responder.close();
      }
    },
  );

  testWidgets('older native library and optional probe refusal preserve v1', (
    tester,
  ) async {
    for (final supported in [false, true]) {
      final provider = _Provider()..supportsProgressive = supported;
      final actions = <int>[];
      final responder = ConnectedEngineResponder(
        provider: provider,
        isCurrent: () => true,
        submit: (body, canIssue) async {
          if (!canIssue()) return null;
          actions.add(body[1]);
          return body[1] != 8 && body[1] != 4;
        },
      );
      responder.setProgressiveCapability(true);
      responder.setAvailable(true);
      await tester.pump();
      expect(actions, supported ? [8, 4, 1] : [1]);
      responder.accept(_request(1));
      expect(provider.requests, hasLength(1));
      provider.searches.single.completion.complete(
        const ConnectedEngineResult(from: 52, to: 36),
      );
      await tester.pump();
      expect(actions.last, 2);
      responder.close();
    }
  });

  testWidgets(
    'one continuous search coalesces changes and always sends final',
    (tester) async {
      final provider = _Provider();
      final replies = <List<int>>[];
      final events = <String>[];
      final responder = ConnectedEngineResponder(
        provider: provider,
        isCurrent: () => true,
        onSearchEvent: (event, id, purpose) =>
            events.add('$event/$id/${purpose.wireValue}'),
        submit: (body, canIssue) async {
          if (!canIssue()) return null;
          replies.add(body.toList());
          return true;
        },
      );
      responder.setProgressiveCapability(true);
      responder.setAvailable(true);
      await tester.pump();
      responder.accept(_request(19, version: 2, budgetMs: 5000, purpose: 3));
      final native = provider.searches.single;
      const first = ConnectedEngineResult(from: 52, to: 36);
      const second = ConnectedEngineResult(from: 51, to: 35);
      const discarded = ConnectedEngineResult(from: 50, to: 34);
      const third = ConnectedEngineResult(from: 49, to: 33);
      const fourth = ConnectedEngineResult(from: 48, to: 32);
      native.roots.add(first);
      await tester.pump();
      native.roots.add(first);
      native.roots.add(discarded);
      native.roots.add(second);
      await tester.pump(const Duration(milliseconds: 749));
      expect(replies.map((b) => b[1]), [8, 5]);
      await tester.pump(const Duration(milliseconds: 1));
      expect(replies.last.sublist(6, 8), [51, 35]);
      native.roots.add(third);
      await tester.pump(const Duration(milliseconds: 1250));
      native.roots.add(fourth);
      await tester.pump(const Duration(milliseconds: 1750));
      native.roots.add(discarded);
      native.completion.complete(fourth);
      await tester.pump();
      expect(provider.requests.single.requestId, 19);
      expect(replies.map((b) => b[1]), [8, 5, 5, 5, 5, 6]);
      expect(replies.last.sublist(6), replies[4].sublist(6));
      expect(events, ['start/19/3', 'first/19/3', 'final/19/3']);
      responder.close();
    },
  );

  testWidgets(
    'only latest v2 request survives worker retirement and stale replay',
    (tester) async {
      final provider = _Provider();
      final replies = <List<int>>[];
      final responder = ConnectedEngineResponder(
        provider: provider,
        isCurrent: () => true,
        submit: (body, canIssue) async {
          if (!canIssue()) return null;
          replies.add(body.toList());
          return true;
        },
      );
      responder.setProgressiveCapability(true);
      responder.setAvailable(true);
      await tester.pump();
      for (var id = 1; id <= 3; id++) {
        responder.accept(_request(id, version: 2, budgetMs: 5000));
        if (id != 3) responder.accept(_cancel(id, version: 2));
      }
      final old = provider.searches.single;
      expect(old.cancellations, 1);
      old.roots.add(const ConnectedEngineResult(from: 52, to: 36));
      old.completion.complete(const ConnectedEngineResult(from: 52, to: 36));
      await tester.pump();
      expect(provider.requests.map((r) => r.requestId), [1, 3]);
      responder.accept(_request(3, version: 2, budgetMs: 5000));
      expect(provider.searches, hasLength(2));
      final current = provider.searches.last;
      responder.accept(_cancel(3)); // A stale packet from the other protocol.
      expect(current.cancellations, 0);
      current.completion.complete(
        const ConnectedEngineResult(from: 51, to: 35),
      );
      await tester.pump();
      expect(replies.map((b) => b[1]), [8, 6]);
      expect(replies.last[2], 3);
      responder.close();
    },
  );

  testWidgets('a queued v2 request expires at its original deadline', (
    tester,
  ) async {
    final provider = _Provider();
    final replies = <List<int>>[];
    final responder = ConnectedEngineResponder(
      provider: provider,
      isCurrent: () => true,
      submit: (body, canIssue) async {
        if (!canIssue()) return null;
        replies.add(body.toList());
        return true;
      },
    );
    responder.setAvailable(true);
    await tester.pump();
    responder.accept(_request(1));
    // An unnegotiated packet cannot displace or advance past authorized v1.
    responder.accept(_request(2, version: 2, budgetMs: 100));
    expect(provider.searches.single.cancellations, 0);
    responder.setProgressiveCapability(true);
    responder.accept(_cancel(1));
    await tester.pump();
    responder.accept(_request(2, version: 2, budgetMs: 100));
    final old = provider.searches.single;
    expect(old.cancellations, 1);
    await tester.pump(const Duration(milliseconds: 201));
    expect(replies.last, [1, 3, 2, 0, 0, 0]);
    old.completion.complete(const ConnectedEngineResult(from: 52, to: 36));
    await tester.pump();
    responder.accept(_request(2, version: 2, budgetMs: 100));
    expect(provider.requests, hasLength(1));
    responder.close();
  });

  testWidgets(
    'background or replacement fences an unsent refinement and terminal',
    (tester) async {
      for (final close in [true, false]) {
        final provider = _Provider();
        final gate = Completer<void>();
        final sent = <int>[];
        final responder = ConnectedEngineResponder(
          provider: provider,
          isCurrent: () => true,
          submit: (body, canIssue) async {
            if (body[1] == 5) await gate.future;
            if (!canIssue()) return null;
            sent.add(body[1]);
            return true;
          },
        );
        responder.setProgressiveCapability(true);
        responder.setAvailable(true);
        await tester.pump();
        responder.accept(_request(1, version: 2, budgetMs: 5000));
        final old = provider.searches.single;
        old.roots.add(const ConnectedEngineResult(from: 52, to: 36));
        if (close) {
          responder.close();
        } else {
          responder.setAvailable(false);
        }
        old.completion.complete(const ConnectedEngineResult(from: 52, to: 36));
        gate.complete();
        await tester.pump();
        expect(sent, close ? [8] : [8, 0]);
        responder.close();
      }
    },
  );

  testWidgets(
    'terminal supersedes only an unissued provisional and sends once',
    (tester) async {
      final provider = _Provider();
      final gate = Completer<void>();
      final sent = <int>[];
      final responder = ConnectedEngineResponder(
        provider: provider,
        isCurrent: () => true,
        submit: (body, canIssue) async {
          if (body[1] == 5) await gate.future;
          if (!canIssue()) return null;
          sent.add(body[1]);
          return true;
        },
      );
      responder.setProgressiveCapability(true);
      responder.setAvailable(true);
      await tester.pump();
      responder.accept(_request(1, version: 2, budgetMs: 5000));
      final old = provider.searches.single;
      const move = ConnectedEngineResult(from: 52, to: 36);
      old.roots.add(move);
      old.completion.complete(move);
      await tester.pump();
      gate.complete();
      await tester.pump();
      expect(sent, [8, 6]);
      responder.close();
    },
  );

  testWidgets('retired session completion cannot write into a replacement', (
    tester,
  ) async {
    final provider = _Provider();
    final writes = <List<int>>[];
    var current = true;
    final responder = ConnectedEngineResponder(
      provider: provider,
      isCurrent: () => current,
      submit: (body, canIssue) async {
        if (!canIssue()) return false;
        writes.add(body.toList());
        return true;
      },
    );
    responder.setAvailable(true);
    await tester.pump();
    responder.accept(_request(1));
    current = false;
    responder.close();
    provider.searches.single.completion.complete(
      const ConnectedEngineResult(from: 52, to: 36),
    );
    await tester.pump();
    expect(writes, [
      [1, 1],
    ]);
  });
}
