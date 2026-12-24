// SPDX-License-Identifier: MPL-2.0
// Copyright (c) Foxie Products, LLC

import 'dart:async';

/// Wait for a peer receipt even if the local transport has already returned.
/// A failed submission may finish the wait early. If either times out, query
/// exactly once using the original inbox. The consumer owns the second wait
/// and any durable-operation reconciliation. This never resubmits the write.
Future<T> recoverObjectReceipt<T>({
  required Future<T> receipt,
  Future<void>? submission,
  required Future<void> Function() query,
  required Future<T> Function() afterQuery,
}) async {
  try {
    if (submission == null) return await receipt;
    return await _receiptOrFailure(submission, receipt);
  } on TimeoutException {
    await query();
    return afterQuery();
  }
}

Future<T> _receiptOrFailure<T>(Future<void> transport, Future<T> receipt) {
  final completion = Completer<T>();
  unawaited(
    transport.then<void>(
      (_) {},
      onError: (Object error, StackTrace stackTrace) {
        if (!completion.isCompleted) {
          completion.completeError(error, stackTrace);
        }
      },
    ),
  );
  unawaited(
    receipt.then<void>(
      (value) {
        if (!completion.isCompleted) completion.complete(value);
      },
      onError: (Object error, StackTrace stackTrace) {
        if (!completion.isCompleted) {
          completion.completeError(error, stackTrace);
        }
      },
    ),
  );
  return completion.future;
}
