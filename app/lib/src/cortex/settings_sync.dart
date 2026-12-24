// SPDX-License-Identifier: MPL-2.0
// Copyright (c) Foxie Products, LLC

import 'dart:typed_data';

/// Returns whether [candidate] is newer than [previous] in a wrapping uint32
/// revision space. Equal values are not newer; half-range comparisons are
/// intentionally treated as stale because their order is ambiguous.
bool isNewerRevision32(int candidate, int previous) {
  if (candidate < 0 ||
      candidate > 0xffffffff ||
      previous < 0 ||
      previous > 0xffffffff) {
    return false;
  }
  final delta = (candidate - previous) & 0xffffffff;
  return delta != 0 && delta < 0x80000000;
}

/// Assembles fragmented State and revision-matched extension values without
/// knowing the schema carried by any of those values.
///
/// [revision] passed to [accept] is an opaque State publication identity (the
/// CRC identity used by the transport). It is deliberately independent from
/// the uint32 application revision returned by [revisionOf].
final class RevisionedStateAssembler<T extends Object> {
  RevisionedStateAssembler({
    required List<int> fragmentCodes,
    required List<int> fragmentLengths,
    required T? Function(Uint8List) decode,
    required int Function(T) revisionOf,
    required Map<int, T? Function(Uint8List)> extensions,
    required T? Function(T base, Map<int, T> extensions) join,
  }) : _fragmentCodes = List<int>.unmodifiable(fragmentCodes),
       _fragmentLengths = List<int>.unmodifiable(fragmentLengths),
       _decode = decode,
       _revisionOf = revisionOf,
       _extensionDecoders = Map<int, T? Function(Uint8List)>.unmodifiable(
         extensions,
       ),
       _join = join,
       _fragments = List<Uint8List?>.filled(fragmentCodes.length, null) {
    if (fragmentCodes.isEmpty ||
        fragmentCodes.length != fragmentLengths.length ||
        fragmentCodes.any((code) => code < 0 || code > 0xff) ||
        fragmentCodes.toSet().length != fragmentCodes.length ||
        fragmentLengths.any((length) => length < 0) ||
        extensions.keys.any((code) => code < 0 || code > 0xff) ||
        extensions.keys.any(fragmentCodes.contains)) {
      throw ArgumentError('Invalid revisioned State fragment configuration');
    }
  }

  static const int _lastStateIdentity = 0xfffffffe;
  final List<int> _fragmentCodes;
  final List<int> _fragmentLengths;
  final T? Function(Uint8List) _decode;
  final int Function(T) _revisionOf;
  final Map<int, T? Function(Uint8List)> _extensionDecoders;
  final T? Function(T base, Map<int, T> extensions) _join;
  final List<Uint8List?> _fragments;
  final Map<int, T> _extensionValues = <int, T>{};
  final Map<int, int> _publishedExtensionIdentities = <int, int>{};
  int? _assemblyIdentity;
  int? _publishedBaseIdentity;
  T? _base;

  bool get isIncomplete =>
      (_assemblyIdentity != null && _fragments.any((part) => part == null)) ||
      (_base != null &&
          _extensionValues.values.any(
            (extension) => _safeRevision(extension) != _safeRevision(_base!),
          ));

  /// Accepts one state fragment or extension. Returns a newly complete joined
  /// value, or the base value when a newer base has no matching extensions yet.
  T? accept({
    required int code,
    required int revision,
    required Uint8List body,
  }) {
    if (revision <= 0 || revision > _lastStateIdentity) return null;
    final extensionDecoder = _extensionDecoders[code];
    if (extensionDecoder != null) {
      return _acceptExtension(code, revision, body, extensionDecoder);
    }
    final index = _fragmentCodes.indexOf(code);
    if (index < 0 ||
        body.length != _fragmentLengths[index] ||
        (revision == _publishedBaseIdentity && _assemblyIdentity == null)) {
      return null;
    }
    if (_assemblyIdentity != revision) {
      _clearFragments();
      _assemblyIdentity = revision;
    }
    _fragments[index] = Uint8List.fromList(body);
    if (_fragments.any((part) => part == null)) return null;

    final payload = Uint8List(
      _fragmentLengths.fold<int>(0, (sum, n) => sum + n),
    );
    var offset = 0;
    for (final fragment in _fragments) {
      final bytes = fragment!;
      payload.setRange(offset, offset + bytes.length, bytes);
      offset += bytes.length;
    }
    T? decoded;
    try {
      decoded = _decode(payload);
    } catch (_) {
      decoded = null;
    }
    final decodedRevision = decoded == null ? null : _safeRevision(decoded);
    if (decoded == null || decodedRevision == null) {
      _clearFragments();
      _assemblyIdentity = revision;
      return null;
    }
    final prior = _base;
    if (prior != null) {
      final priorRevision = _safeRevision(prior);
      if (priorRevision == null ||
          (decodedRevision != priorRevision &&
              !isNewerRevision32(decodedRevision, priorRevision))) {
        _clearFragments();
        return null;
      }
    }

    final replay = _publishedBaseIdentity == revision;
    _publishedBaseIdentity = revision;
    _base = decoded;
    _clearFragments();
    if (replay) return null;
    return _joinedValue(decoded) ?? decoded;
  }

  T? _acceptExtension(
    int code,
    int revision,
    Uint8List body,
    T? Function(Uint8List) decodeExtension,
  ) {
    if (_publishedExtensionIdentities[code] == revision) return null;
    T? decoded;
    try {
      decoded = decodeExtension(Uint8List.fromList(body));
    } catch (_) {
      return null;
    }
    if (decoded == null) return null;
    final decodedRevision = _safeRevision(decoded);
    if (decodedRevision == null) return null;
    final prior = _extensionValues[code];
    if (prior != null) {
      final priorRevision = _safeRevision(prior);
      if (priorRevision == null ||
          (decodedRevision != priorRevision &&
              !isNewerRevision32(decodedRevision, priorRevision))) {
        return null;
      }
    }
    _extensionValues[code] = decoded;
    _publishedExtensionIdentities[code] = revision;
    final base = _base;
    if (base == null) return null;
    return _joinedValue(base);
  }

  T? _joinedValue(T base) {
    if (_extensionValues.isEmpty ||
        _extensionValues.values.any(
          (extension) => _safeRevision(extension) != _safeRevision(base),
        )) {
      return null;
    }
    return _join(base, Map<int, T>.unmodifiable(_extensionValues));
  }

  int? _safeRevision(T value) {
    try {
      final revision = _revisionOf(value);
      return revision >= 0 && revision <= 0xffffffff ? revision : null;
    } catch (_) {
      return null;
    }
  }

  void clear() {
    _publishedBaseIdentity = null;
    _base = null;
    _extensionValues.clear();
    _publishedExtensionIdentities.clear();
    _clearFragments();
  }

  void _clearFragments() {
    _assemblyIdentity = null;
    for (var index = 0; index < _fragments.length; index += 1) {
      _fragments[index] = null;
    }
  }
}
