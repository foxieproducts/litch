// SPDX-License-Identifier: MPL-2.0
// Copyright (c) Foxie Products, LLC
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace fxc {

enum class StorageStageFailure : std::uint8_t {
  None,
  Prepare,
  Open,
  TooLarge,
  Write,
  Incomplete,
  Empty,
};

struct StorageStageResult {
  StorageStageFailure failure = StorageStageFailure::None;
  std::size_t bytes = 0U;
  std::uint32_t hash = 0U;
  bool removeCandidate = false;
  bool confirmedFailure = false;
};

struct StorageVerifyResult {
  bool matches = false;
  bool confirmedFailure = false;
  std::size_t actualBytes = 0U;
  std::uint32_t actualHash = 0U;
};

struct StorageTransactionPlan {
  const char* primary = nullptr;
  const char* pending = nullptr;
  const char* backup = nullptr;
  const char* candidate = nullptr;
  bool preservePending = false;
  bool replacePending = false;
  bool verifyCandidate = true;
};

enum class StorageTransactionFailure : std::uint8_t {
  None,
  InvalidPlan,
  StageWrite,
  Verification,
  PendingReplacement,
  BackupRotation,
  Promotion,
  PendingCleanup,
};

struct StorageTransactionResult {
  StorageTransactionFailure failure = StorageTransactionFailure::None;
  StorageStageFailure stageFailure = StorageStageFailure::None;
  std::size_t bytes = 0U;
  std::uint32_t hash = 0U;
  std::uint8_t attempts = 0U;
  bool verified = false;
  bool confirmedFailure = false;

  explicit operator bool() const {
    return failure == StorageTransactionFailure::None;
  }
};

// Ops supplies filesystem actions and one stage-write/readback attempt. Its
// methods keep platform access leases and error classification at the I/O edge.
//
// Required methods:
//   StorageStageResult WriteCandidate(const char* path)
//   StorageVerifyResult VerifyCandidate(const char*, uint32_t, size_t)
//   void OnVerifyFailure(uint8_t, uint32_t, size_t, const StorageVerifyResult&)
//   void OnVerifyRetry(uint8_t, uint32_t, size_t)
//   bool Exists(const char*)
//   bool Remove(const char*)
//   bool Rename(const char*, const char*)
//   void RemoveOldBackup(const char*)
//   void RestoreBackup(const char*, const char*)
//   bool DefinitelyMissing(const char*)
//   void SetCandidatePath(const char*)
template <typename Ops>
StorageTransactionResult RunStorageTransaction(
    const StorageTransactionPlan& plan, Ops& ops) {
  StorageTransactionResult result{};
  const auto nonempty = [](const char* path) {
    return path != nullptr && path[0] != '\0';
  };
  const auto same = [](const char* left, const char* right) {
    return std::strcmp(left, right) == 0;
  };
  if (!nonempty(plan.primary) || !nonempty(plan.pending) ||
      !nonempty(plan.backup) || !nonempty(plan.candidate) ||
      same(plan.primary, plan.pending) || same(plan.primary, plan.backup) ||
      same(plan.pending, plan.backup) || same(plan.candidate, plan.primary) ||
      same(plan.candidate, plan.backup) ||
      (plan.preservePending && same(plan.candidate, plan.pending))) {
    result.failure = StorageTransactionFailure::InvalidPlan;
    return result;
  }

  const char* candidate = plan.candidate;
  ops.SetCandidatePath(candidate);
  bool verified = false;
  bool confirmedVerificationFailure = false;

  for (std::uint8_t attempt = 0U; attempt < 2U; ++attempt) {
    result.attempts = static_cast<std::uint8_t>(attempt + 1U);
    const StorageStageResult stage = ops.WriteCandidate(candidate);
    if (stage.failure != StorageStageFailure::None) {
      if (stage.removeCandidate) {
        (void)ops.Remove(candidate);
      }
      result.failure = StorageTransactionFailure::StageWrite;
      result.stageFailure = stage.failure;
      result.bytes = stage.bytes;
      result.hash = stage.hash;
      result.confirmedFailure = stage.confirmedFailure;
      return result;
    }

    result.bytes = stage.bytes;
    result.hash = stage.hash;
    if (!plan.verifyCandidate) {
      break;
    }

    const StorageVerifyResult check =
        ops.VerifyCandidate(candidate, stage.hash, stage.bytes);
    if (check.matches) {
      verified = true;
      if (attempt != 0U) {
        ops.OnVerifyRetry(attempt, stage.hash, stage.bytes);
      }
      break;
    }

    confirmedVerificationFailure =
        confirmedVerificationFailure || check.confirmedFailure;
    ops.OnVerifyFailure(attempt, stage.hash, stage.bytes, check);
    (void)ops.Remove(candidate);
    if (attempt == 1U) {
      result.failure = StorageTransactionFailure::Verification;
      result.stageFailure = StorageStageFailure::None;
      result.confirmedFailure = confirmedVerificationFailure;
      return result;
    }
  }

  result.verified = verified;
  if (plan.preservePending && plan.replacePending) {
    if (!ops.Rename(candidate, plan.pending)) {
      result.failure = StorageTransactionFailure::PendingReplacement;
      return result;
    }
    candidate = plan.pending;
    ops.SetCandidatePath(candidate);
  }

  if (ops.Exists(plan.primary)) {
    ops.RemoveOldBackup(plan.backup);
    if (!ops.Rename(plan.primary, plan.backup)) {
      result.failure = StorageTransactionFailure::BackupRotation;
      return result;
    }
  }

  if (!ops.Rename(candidate, plan.primary)) {
    ops.RestoreBackup(plan.backup, plan.primary);
    result.failure = StorageTransactionFailure::Promotion;
    return result;
  }

  if (plan.preservePending && !ops.Remove(plan.pending) &&
      !ops.DefinitelyMissing(plan.pending)) {
    result.failure = StorageTransactionFailure::PendingCleanup;
    return result;
  }

  return result;
}


} // namespace fxc
