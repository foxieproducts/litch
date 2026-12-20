import 'dart:async';
import 'dart:ffi';
import 'dart:io';
import 'dart:isolate';

import 'package:ffi/ffi.dart';

import '../services/connected_engine_provider.dart';

const _abiVersion = 1;
const _fenCapacity = 128;
const _prefixCapacity = 16;
const _absentSquare = 255;
const _unknownClock = 65535;

// These two structs mirror litch_hint.h. Both calls carry their ABI size.
final class _NativeRequest extends Struct {
  @Uint32()
  external int abiVersion;
  @Uint32()
  external int structSize;
  @Uint64()
  external int requestId;
  @Uint32()
  external int purpose;
  @Uint32()
  external int phase;
  @Uint32()
  external int selectedLevel;
  @Uint32()
  external int effectiveLevel;
  @Uint32()
  external int quickClassic;
  @Uint32()
  external int canonicalStart;
  @Uint32()
  external int duckOrigin;
  @Uint32()
  external int budgetMs;
  @Uint32()
  external int minimumCalculationMs;
  @Uint32()
  external int maxNodes;
  @Uint32()
  external int maxDepth;
  @Uint32()
  external int firstRootNodeReserve;
  @Uint32()
  external int reversibleHalfmoves;
  @Uint32()
  external int rngSeed;
  @Uint32()
  external int openingCount;
  @Array(_fenCapacity)
  external Array<Uint8> fen;
  @Array(_prefixCapacity)
  external Array<Uint8> openingFrom;
  @Array(_prefixCapacity)
  external Array<Uint8> openingTo;
}

final class _NativeResult extends Struct {
  @Uint32()
  external int abiVersion;
  @Uint32()
  external int structSize;
  @Uint64()
  external int requestId;
  @Uint64()
  external int sequence;
  @Uint32()
  external int status;
  @Int32()
  external int errorCode;
  @Uint32()
  external int candidateAvailable;
  @Uint32()
  external int purpose;
  @Uint32()
  external int phase;
  @Uint32()
  external int from;
  @Uint32()
  external int to;
  @Uint32()
  external int promotion;
  @Uint32()
  external int duckDestination;
  @Uint32()
  external int capturedKing;
  @Uint32()
  external int analyzedFrom;
  @Uint32()
  external int analyzedTo;
  @Uint32()
  external int analyzedPromotion;
  @Uint32()
  external int candidateSource;
  @Uint32()
  external int rootKind;
  @Uint32()
  external int completedDepth;
  @Uint32()
  external int completedNodes;
  @Uint32()
  external int totalNodes;
  @Int32()
  external int rawScore;
  @Uint32()
  external int scoreKind;
  @Int32()
  external int scoreValue;
  @Uint32()
  external int scorePerspective;
  @Uint32()
  external int elapsedMs;
  @Uint32()
  external int searchMs;
  @Uint32()
  external int bookOrderingUsed;
  @Uint32()
  external int halfmoveClockKnown;
  @Uint32()
  external int preRootHistorySupported;
  @Uint32()
  external int stackLimitedNodes;
  @Uint32()
  external int interrupted;
  @Uint32()
  external int noviceChoiceUsed;
  @Array(4)
  external Array<Uint32> reserved;
}

DynamicLibrary _openLibrary(String? localLibraryPath) {
  if (localLibraryPath != null) return DynamicLibrary.open(localLibraryPath);
  return Platform.isIOS
      ? DynamicLibrary.process()
      : DynamicLibrary.open('liblitch_hint.so');
}

typedef _DestroyNative = Void Function(Pointer<Void>);
typedef _SubmitNative = Int32 Function(Pointer<Void>, Pointer<_NativeRequest>);
typedef _Submit = int Function(Pointer<Void>, Pointer<_NativeRequest>);

_Submit? _progressiveSubmit(DynamicLibrary library) {
  if (!library.providesSymbol('litch_hint_submit_v2')) return null;
  return library.lookupFunction<_SubmitNative, _Submit>('litch_hint_submit_v2');
}

void _destroyOnWorker(int address, String? localLibraryPath) {
  final destroy = _openLibrary(localLibraryPath)
      .lookupFunction<_DestroyNative, void Function(Pointer<Void>)>(
        'litch_hint_destroy',
      );
  destroy(Pointer<Void>.fromAddress(address));
}

final class _Bindings {
  _Bindings(DynamicLibrary library)
    : submitV2 = _progressiveSubmit(library),
      version = library.lookupFunction<Uint32 Function(), int Function()>(
        'litch_hint_abi_version',
      ),
      create = library
          .lookupFunction<Pointer<Void> Function(), Pointer<Void> Function()>(
            'litch_hint_create',
          ),
      submit = library
          .lookupFunction<
            Int32 Function(Pointer<Void>, Pointer<_NativeRequest>),
            int Function(Pointer<Void>, Pointer<_NativeRequest>)
          >('litch_hint_submit'),
      poll = library
          .lookupFunction<
            Int32 Function(Pointer<Void>, Uint64, Pointer<_NativeResult>),
            int Function(Pointer<Void>, int, Pointer<_NativeResult>)
          >('litch_hint_poll'),
      stop = library
          .lookupFunction<
            Int32 Function(Pointer<Void>, Uint64),
            int Function(Pointer<Void>, int)
          >('litch_hint_stop');

  final int Function() version;
  final Pointer<Void> Function() create;
  final int Function(Pointer<Void>, Pointer<_NativeRequest>) submit;
  final _Submit? submitV2;
  final int Function(Pointer<Void>, int, Pointer<_NativeResult>) poll;
  final int Function(Pointer<Void>, int) stop;
}

/// A single native worker shared across board connections. Native request IDs
/// increase independently from the board's connection-scoped request IDs.
final class NativeConnectedEngine
    implements ProgressiveConnectedEngineProvider {
  NativeConnectedEngine._(this._bindings, this._engine, this._localLibraryPath);

  /// VirtualLitch tests supply a host build of the same C ABI library.
  static NativeConnectedEngine? tryOpen({String? localLibraryPath}) {
    if (localLibraryPath == null && !Platform.isIOS && !Platform.isAndroid) {
      return null;
    }
    try {
      final bindings = _Bindings(_openLibrary(localLibraryPath));
      if (bindings.version() != _abiVersion) return null;
      final engine = bindings.create();
      return engine == nullptr
          ? null
          : NativeConnectedEngine._(bindings, engine, localLibraryPath);
    } on ArgumentError {
      // A package without the optional native bridge keeps board-side search.
      return null;
    }
  }

  final _Bindings _bindings;
  final Pointer<Void> _engine;
  final String? _localLibraryPath;
  _NativeSearch? _active;
  var _nextRequestId = 0;
  var _closed = false;

  @override
  bool get isAvailable => !_closed;
  @override
  bool get supportsProgressive => _bindings.submitV2 != null;

  @override
  ConnectedEngineSearch start(ConnectedEngineRequest request) {
    if (_closed) return const _UnavailableSearch();
    final submit = switch (request.wireVersion) {
      1 => _bindings.submit,
      2 => _bindings.submitV2,
      _ => null,
    };
    if (submit == null) return const _UnavailableSearch();
    final fen = request.fen.codeUnits;
    final prefix = request.openingPrefix;
    if (fen.isEmpty ||
        fen.length >= _fenCapacity ||
        fen.any((byte) => byte < 32 || byte > 126) ||
        prefix.length > _prefixCapacity) {
      return const _UnavailableSearch();
    }

    _active?.cancel();
    final id = ++_nextRequestId;
    final input = calloc<_NativeRequest>();
    try {
      final value = input.ref;
      value
        ..abiVersion = _abiVersion
        ..structSize = sizeOf<_NativeRequest>()
        ..requestId = id
        ..purpose = request.purpose.wireValue
        ..phase = request.phase.wireValue
        ..selectedLevel = request.selectedLevel
        ..effectiveLevel = request.effectiveLevel
        ..quickClassic = request.quickClassic ? 1 : 0
        ..canonicalStart = request.canonicalStart ? 1 : 0
        ..duckOrigin = request.duckOrigin ?? _absentSquare
        ..budgetMs = request.maxTime.inMilliseconds
        ..minimumCalculationMs = request.minCalcTime.inMilliseconds
        ..maxNodes = request.maxNodes
        ..maxDepth = request.maxDepth
        ..firstRootNodeReserve = request.firstRootReserve
        ..reversibleHalfmoves = request.clock ?? _unknownClock
        ..rngSeed = request.seed
        ..openingCount = prefix.length;
      for (var i = 0; i < fen.length; i++) {
        value.fen[i] = fen[i];
      }
      for (var i = 0; i < prefix.length; i++) {
        value.openingFrom[i] = prefix[i].from;
        value.openingTo[i] = prefix[i].to;
      }
      if (submit(_engine, input) != 0) {
        return const _UnavailableSearch();
      }
    } finally {
      calloc.free(input);
    }

    final search = _NativeSearch(
      bindings: _bindings,
      engine: _engine,
      id: id,
      purpose: request.purpose.wireValue,
      phase: request.phase.wireValue,
      progressive: request.progressiveHint,
      budget: request.maxTime,
    );
    _active = search;
    unawaited(
      search.result.then((_) {
        if (identical(_active, search)) _active = null;
      }),
    );
    return search;
  }

  Future<void> close() async {
    if (_closed) return;
    _closed = true;
    _active?.cancel();
    final address = _engine.address;
    final localLibraryPath = _localLibraryPath;
    // Native destroy joins its worker. Do that join on a separate isolate.
    await Isolate.run(() => _destroyOnWorker(address, localLibraryPath));
  }
}

final class _UnavailableSearch implements ConnectedEngineSearch {
  const _UnavailableSearch();

  @override
  Future<ConnectedEngineResult?> get result => Future.value();

  @override
  void cancel() {}
}

final class _NativeSearch implements ProgressiveConnectedEngineSearch {
  _NativeSearch({
    required this.bindings,
    required this.engine,
    required this.id,
    required this.purpose,
    required this.phase,
    required this.progressive,
    required Duration budget,
  }) : _timeout = budget + const Duration(milliseconds: 75) {
    _timer = Timer.periodic(const Duration(milliseconds: 10), (_) => _poll());
  }

  final _Bindings bindings;
  final Pointer<Void> engine;
  final int id;
  final int purpose;
  final int phase;
  final bool progressive;
  final _refinements = StreamController<ConnectedEngineResult>.broadcast();
  int _lastSequence = 0;
  final Duration _timeout;
  final _elapsed = Stopwatch()..start();
  final _result = Completer<ConnectedEngineResult?>();
  final _snapshot = calloc<_NativeResult>();
  late final Timer _timer;

  @override
  Future<ConnectedEngineResult?> get result => _result.future;
  @override
  Stream<ConnectedEngineResult> get refinements => _refinements.stream;

  @override
  void cancel() {
    if (_result.isCompleted) return;
    bindings.stop(engine, id);
    _finish(null);
  }

  void _poll() {
    _snapshot.ref.structSize = sizeOf<_NativeResult>();
    final code = bindings.poll(engine, id, _snapshot);
    final out = _snapshot.ref;
    if (code != 0 || out.abiVersion != _abiVersion || out.requestId != id) {
      cancel();
      return;
    }
    final hasMove =
        out.errorCode == 0 &&
        out.candidateAvailable == 1 &&
        out.purpose == purpose &&
        out.phase == phase;
    ConnectedEngineResult move() => ConnectedEngineResult(
      from: out.from,
      to: out.to,
      promotion: out.promotion,
      duckDestination: out.duckDestination,
      cpuRoot: _selectedCpuRoot(out),
    );
    if (out.status == 3) {
      _finish(hasMove ? move() : null);
    } else if (progressive &&
        out.status == 2 &&
        hasMove &&
        out.sequence > _lastSequence &&
        out.completedDepth > 0 &&
        out.scoreKind != 0 &&
        (out.rootKind == 1 || out.rootKind == 2 || out.rootKind == 3)) {
      _lastSequence = out.sequence;
      _refinements.add(move());
    } else if (out.status != 1 && out.status != 2) {
      _finish(null);
    } else if (_elapsed.elapsed >= _timeout) {
      cancel();
    }
  }

  ConnectedEngineCpuRoot? _selectedCpuRoot(_NativeResult out) {
    // Novice sampling can choose a move different from the analyzed root.
    // The analyzed depth then provides no evidence for the returned move.
    if (out.status != 3 ||
        purpose != ConnectedEnginePurpose.cpu.wireValue ||
        phase != ConnectedEnginePhase.classic.wireValue ||
        out.candidateSource != 0 ||
        (out.rootKind != 1 && out.rootKind != 2) ||
        (out.scoreKind != 1 && out.scoreKind != 2) ||
        out.completedDepth == 0 ||
        out.from != out.analyzedFrom ||
        out.to != out.analyzedTo ||
        out.promotion != out.analyzedPromotion) {
      return null;
    }
    return (completedDepth: out.completedDepth, fullRoot: out.rootKind == 2);
  }

  void _finish(ConnectedEngineResult? move) {
    _timer.cancel();
    _elapsed.stop();
    calloc.free(_snapshot);
    _result.complete(move);
    unawaited(_refinements.close());
  }
}
