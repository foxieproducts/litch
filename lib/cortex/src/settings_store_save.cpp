// SPDX-License-Identifier: MPL-2.0
// Copyright (c) Foxie Products, LLC

#include "settings_store_internal.hpp"

#include <cstdio>
#include <cerrno>
#include <cstring>

#ifndef ARDUINO

#include <sys/stat.h>
#include <sys/types.h>
#endif

#include "fxc/settings_store.hpp"

#include "fxc/logger.hpp"
#include "fxc/storage.hpp"
#include "fxc/storage.hpp"

#ifdef ARDUINO
#include <LittleFS.h>
#include <Print.h>
#endif

namespace fxc {

namespace {

static constexpr uint32_t FNV1A32_OFFSET_BASIS = 2166136261u;
static constexpr uint32_t FNV1A32_PRIME = 16777619u;

uint32_t Fnv1a32UpdateByte(uint32_t h, const uint8_t b) {
    h ^= static_cast<uint32_t>(b);
    h *= FNV1A32_PRIME;
    return h;
}

uint32_t Fnv1a32UpdateBytes(uint32_t h, const uint8_t* data, const size_t n) {
    for (size_t i = 0; i < n; ++i) {
        h = Fnv1a32UpdateByte(h, data[i]);
    }
    return h;
}

#ifndef ARDUINO
bool EnsureParentDirsExist(const char* path) {
    if (path == nullptr || path[0] == '\0') {
        return true;
    }

    char buf[SETTINGS_STORE_PATH_CAPACITY] = {};
    std::strncpy(buf, path, sizeof(buf) - 1);

    for (char* p = buf; *p != '\0'; ++p) {
        if (*p != '/') {
            continue;
        }

        *p = '\0';
        if (buf[0] != '\0') {
            if (::mkdir(buf, 0755) != 0 && errno != EEXIST) {
                *p = '/';
                return false;
            }
        }
        *p = '/';
    }

    return true;
}
#endif

struct SaveAccess {
    SettingsStore::StorageAccessCallback& before;
    SettingsStore::StorageAccessCallback& after;
    SettingsStore::SaveOperationCallback& observer;
    uint32_t generation;
    const char* primary;
    SettingsSavePathRole staging = SettingsSavePathRole::Pending;

    SettingsSavePathRole Role(const char* path) const {
        if (std::strcmp(path, primary) == 0) return SettingsSavePathRole::Primary;
        const size_t length = std::strlen(primary);
        if (std::strncmp(path, primary, length) != 0) return SettingsSavePathRole::None;
        const char* suffix = path + length;
        if (std::strcmp(suffix, ".tmp") == 0) return SettingsSavePathRole::Pending;
        if (std::strcmp(suffix, ".retry") == 0) return SettingsSavePathRole::Retry;
        if (std::strcmp(suffix, ".bak") == 0) return SettingsSavePathRole::Backup;
        return SettingsSavePathRole::None;
    }
};

class StorageAccessScope final {
  public:
    StorageAccessScope(SaveAccess& storage, SettingsSaveOperationKind kind,
                       SettingsSavePathRole path, size_t bytes = 0U,
                       SettingsSavePathRole destination = SettingsSavePathRole::None)
        : m_storage(storage) {
        m_operation.saveGeneration = storage.generation;
        m_operation.kind = kind;
        m_operation.path = path;
        m_operation.destination = destination;
        m_operation.requestedBytes = static_cast<uint32_t>(bytes);
        if (storage.before) storage.before();
        m_startedMs = fxc::Millis();
    }

    ~StorageAccessScope() {
        const int operationError = errno;
        const uint32_t durationMs = fxc::Millis() - m_startedMs;
        if (m_storage.after) m_storage.after();
        m_operation.durationMs = durationMs;
        m_operation.operationError = m_operation.succeeded ? 0 : operationError;
        errno = operationError;
        if (m_storage.observer) m_storage.observer(m_operation);
        errno = operationError;
    }

    void Result(bool succeeded) { m_operation.succeeded = succeeded; }

  private:
    SaveAccess& m_storage;
    SettingsSaveOperation m_operation{};
    uint32_t m_startedMs = 0U;
};

SettingsPathState ProbePathWithAccess(
    const char* path,
    SaveAccess& storage) {
    StorageAccessScope access(storage, SettingsSaveOperationKind::Probe, storage.Role(path));
    const auto result = ProbeSettingsPath(path);
    access.Result(result != SettingsPathState::Unknown);
    return result;
}

#ifdef ARDUINO

bool MountLittleFsForSave(
    SaveAccess& storage) {
    StorageAccessScope access(storage, SettingsSaveOperationKind::Mount, SettingsSavePathRole::Filesystem);
    const bool result = TryMountLittleFsErasedPartitionSafe(false);
    access.Result(result);
    return result;
}

int OpenLittleFsForWrite(
    const char* path,
    SaveAccess& storage) {
    StorageAccessScope access(storage, SettingsSaveOperationKind::OpenWrite, storage.Role(path));
    const int result = OpenSettingsWriteFile(path);
    access.Result(result >= 0);
    return result;
}

File OpenLittleFsForRead(
    const char* path,
    SaveAccess& storage) {
    StorageAccessScope access(storage, SettingsSaveOperationKind::OpenRead, storage.Role(path));
    errno = 0;
    File result = LittleFS.open(path, "r");
    access.Result(static_cast<bool>(result));
    return result;
}

bool FlushLittleFsFile(
    const int file,
    SaveAccess& storage) {
    StorageAccessScope access(storage, SettingsSaveOperationKind::Sync, storage.staging);
    const bool result = SyncSettingsFile(file);
    access.Result(result);
    return result;
}

bool CloseLittleFsFile(
    const int file,
    SaveAccess& storage) {
    StorageAccessScope access(storage, SettingsSaveOperationKind::CloseWrite, storage.staging);
    const bool result = CloseSettingsFile(file);
    access.Result(result);
    return result;
}

void CloseLittleFsFile(
    File& file,
    SaveAccess& storage) {
    StorageAccessScope access(storage, SettingsSaveOperationKind::CloseRead, storage.staging);
    file.close();
    access.Result(true);
}

int ReadLittleFsFile(
    File& file,
    uint8_t* buffer,
    const size_t size,
    SaveAccess& storage) {
    StorageAccessScope access(storage, SettingsSaveOperationKind::Read, storage.staging, size);
    errno = 0;
    const int result = file.read(buffer, size);
    access.Result(result >= 0 && errno == 0);
    return result;
}

bool LittleFsPathExists(
    const char* path,
    SaveAccess& storage) {
    StorageAccessScope access(storage, SettingsSaveOperationKind::Exists, storage.Role(path));
    // The pinned Arduino FS wrapper opens file data merely to test presence.
    // Keep metadata on the same direct VFS boundary as settings writes.
    const bool result = ProbeSettingsPath(path) == SettingsPathState::Present;
    access.Result(result);
    return result;
}

bool RemoveLittleFsPath(
    const char* path,
    SaveAccess& storage) {
    StorageAccessScope access(storage, SettingsSaveOperationKind::Remove, storage.Role(path));
    const bool result = RemoveSettingsFile(path);
    access.Result(result);
    return result;
}

bool RenameLittleFsPath(
    const char* from,
    const char* to,
    SaveAccess& storage) {
    StorageAccessScope access(storage, SettingsSaveOperationKind::Rename, storage.Role(from), 0U, storage.Role(to));
    const bool result = RenameSettingsFile(from, to);
    access.Result(result);
    return result;
}

struct BufferedHashingPrint final : public Print {
    static constexpr size_t WRITE_CHUNK_BYTES = SETTINGS_SAVE_IO_CHUNK_BYTES;

    const int out;
    SaveAccess& storage;
    uint32_t hash = FNV1A32_OFFSET_BASIS;
    size_t bytesWritten = 0;
    size_t bufferedBytes = 0;
    bool shortWrite = false;
    uint8_t buffer[WRITE_CHUNK_BYTES] = {};

    BufferedHashingPrint(
        const int o,
        SaveAccess& access)
        : out(o),
          storage(access) {}

    size_t write(const uint8_t b) override {
        return write(&b, 1U);
    }

    size_t write(const uint8_t* buffer, size_t size) override {
        if (buffer == nullptr || size == 0U || shortWrite) {
            return 0U;
        }

        size_t accepted = 0U;
        while (accepted < size) {
            const size_t available = WRITE_CHUNK_BYTES - bufferedBytes;
            const size_t remaining = size - accepted;
            const size_t copied = remaining < available ? remaining : available;
            std::memcpy(this->buffer + bufferedBytes,
                        buffer + accepted,
                        copied);
            bufferedBytes += copied;
            accepted += copied;

            if (bufferedBytes == WRITE_CHUNK_BYTES && !FlushBuffered()) {
                break;
            }
        }
        return accepted;
    }

    bool FlushBuffered() {
        if (bufferedBytes == 0U) {
            return !shortWrite;
        }

        const size_t requested = bufferedBytes;
        size_t written = 0U;
        {
            StorageAccessScope access(storage, SettingsSaveOperationKind::Write, storage.staging, requested);
            // The descriptor bypasses Arduino File's additional stdio buffer.
            // fsync/metadata may still erase flash; this bounds submitted data,
            // not the duration of an individual LittleFS operation.
            written = WriteSettingsFile(out, buffer, requested);
            access.Result(written == requested);
        }
        if (written > 0U) {
            hash = Fnv1a32UpdateBytes(hash, buffer, written);
            bytesWritten += written;
        }
        bufferedBytes = 0U;
        shortWrite = shortWrite || (written != requested);
        return !shortWrite;
    }
};

bool TryVerifyTmpFileHashLittleFs(const char* tmpPath,
                                  const uint32_t expectedHash,
                                  const size_t expectedBytes,
                                  uint32_t& outActualHash,
                                  size_t& outActualBytes,
                                  SettingsStore::StorageFailureEvidence& outEvidence,
                                  SaveAccess& storage) {
    outActualHash = FNV1A32_OFFSET_BASIS;
    outActualBytes = 0;
    outEvidence = SettingsStore::StorageFailureEvidence::Unconfirmed;

    File f = OpenLittleFsForRead(tmpPath, storage);
    if (!f) {
        if (errno == EIO) outEvidence = SettingsStore::StorageFailureEvidence::Confirmed;
        return false;
    }

    uint8_t buf[SETTINGS_SAVE_IO_CHUNK_BYTES];
    while (true) {
        const int n = ReadLittleFsFile(
            f, buf, sizeof(buf), storage);
        if (n <= 0) {
            const int readError = errno;
            if (readError != 0) {
                CloseLittleFsFile(f, storage);
                if (readError == EIO) outEvidence = SettingsStore::StorageFailureEvidence::Confirmed;
                return false;
            }
            break;
        }
        outActualHash = Fnv1a32UpdateBytes(outActualHash, buf, static_cast<size_t>(n));
        outActualBytes += static_cast<size_t>(n);
    }

    CloseLittleFsFile(f, storage);
    const bool matches = outActualBytes == expectedBytes && outActualHash == expectedHash;
    if (!matches) outEvidence = SettingsStore::StorageFailureEvidence::Confirmed;
    return matches;
}
#else
bool EnsureParentDirsExistWithAccess(
    const char* path,
    SaveAccess& storage) {
    StorageAccessScope access(storage, SettingsSaveOperationKind::CreateParents, storage.Role(path));
    const bool result = EnsureParentDirsExist(path);
    access.Result(result);
    return result;
}

std::FILE* OpenStdioFile(
    const char* path,
    const char* mode,
    SaveAccess& storage) {
    StorageAccessScope access(storage, mode[0] == 'r' ? SettingsSaveOperationKind::OpenRead : SettingsSaveOperationKind::OpenWrite, storage.Role(path));
    errno = 0;
    std::FILE* result = std::fopen(path, mode);
    access.Result(result != nullptr);
    return result;
}

size_t ReadStdioFile(
    std::FILE* file,
    void* buffer,
    const size_t size,
    SaveAccess& storage) {
    StorageAccessScope access(storage, SettingsSaveOperationKind::Read, storage.staging, size);
    errno = 0;
    const size_t result = std::fread(buffer, 1, size, file);
    access.Result(std::ferror(file) == 0);
    return result;
}

size_t WriteStdioFile(
    std::FILE* file,
    const uint8_t* buffer,
    const size_t size,
    SaveAccess& storage) {
    StorageAccessScope access(storage, SettingsSaveOperationKind::Write, storage.staging, size);
    const size_t result = std::fwrite(buffer, 1, size, file);
    access.Result(result == size);
    return result;
}

bool FlushStdioFile(
    std::FILE* file,
    SaveAccess& storage) {
    StorageAccessScope access(storage, SettingsSaveOperationKind::Sync, storage.staging);
    const bool result = std::fflush(file) == 0;
    access.Result(result);
    return result;
}

bool CloseStdioFile(
    std::FILE* file,
    SaveAccess& storage,
    SettingsSaveOperationKind kind = SettingsSaveOperationKind::CloseWrite) {
    StorageAccessScope access(storage, kind, storage.staging);
    const bool result = std::fclose(file) == 0;
    access.Result(result);
    return result;
}

bool StdioPathExists(
    const char* path,
    SaveAccess& storage) {
    StorageAccessScope access(storage, SettingsSaveOperationKind::Exists, storage.Role(path));
    struct stat info = {};
    const bool result = ::stat(path, &info) == 0;
    access.Result(result);
    return result;
}

bool RemoveStdioPath(
    const char* path,
    SaveAccess& storage) {
    StorageAccessScope access(storage, SettingsSaveOperationKind::Remove, storage.Role(path));
    const bool result = std::remove(path) == 0;
    access.Result(result);
    return result;
}

bool RenameStdioPath(
    const char* from,
    const char* to,
    SaveAccess& storage) {
    StorageAccessScope access(storage, SettingsSaveOperationKind::Rename, storage.Role(from), 0U, storage.Role(to));
    const bool result = std::rename(from, to) == 0;
    access.Result(result);
    return result;
}

struct HashingFileWriter final {
    std::FILE* out = nullptr;
    SaveAccess& storage;
    uint32_t hash = FNV1A32_OFFSET_BASIS;
    size_t bytesWritten = 0;
    bool shortWrite = false;

    HashingFileWriter(
        std::FILE* file,
        SaveAccess& access)
        : out(file),
          storage(access) {}

    size_t write(const uint8_t b) {
        return write(&b, 1);
    }

    size_t write(const uint8_t* buffer, const size_t size) {
        const size_t n = WriteStdioFile(
            out, buffer, size, storage);
        if (n > 0) {
            hash = Fnv1a32UpdateBytes(hash, buffer, n);
            bytesWritten += n;
        }
        shortWrite = shortWrite || (n != size);
        return n;
    }
};

bool TryVerifyTmpFileHashStdio(const char* tmpPath,
                               const uint32_t expectedHash,
                               const size_t expectedBytes,
                               uint32_t& outActualHash,
                               size_t& outActualBytes,
                               SettingsStore::StorageFailureEvidence& outEvidence,
                               SaveAccess& storage) {
    outActualHash = FNV1A32_OFFSET_BASIS;
    outActualBytes = 0;
    outEvidence = SettingsStore::StorageFailureEvidence::Unconfirmed;

    std::FILE* f = OpenStdioFile(tmpPath, "rb", storage);
    if (f == nullptr) {
        if (errno == EIO) outEvidence = SettingsStore::StorageFailureEvidence::Confirmed;
        return false;
    }

    uint8_t buf[SETTINGS_SAVE_IO_CHUNK_BYTES];
    while (true) {
        const size_t n = ReadStdioFile(
            f, buf, sizeof(buf), storage);
        if (std::ferror(f)) {
            const int readError = errno;
            (void)CloseStdioFile(f, storage, SettingsSaveOperationKind::CloseRead);
            if (readError == EIO) outEvidence = SettingsStore::StorageFailureEvidence::Confirmed;
            return false;
        }
        if (n > 0) {
            outActualHash = Fnv1a32UpdateBytes(outActualHash, buf, n);
            outActualBytes += n;
        }
        if (n < sizeof(buf)) {
            break;
        }
    }

    (void)CloseStdioFile(f, storage, SettingsSaveOperationKind::CloseRead);
    const bool matches = outActualBytes == expectedBytes && outActualHash == expectedHash;
    if (!matches) outEvidence = SettingsStore::StorageFailureEvidence::Confirmed;
    return matches;
}
#endif

class SettingsSaveTransactionOps final {
 public:
    SettingsSaveTransactionOps(SaveAccess& access, JsonDocument& document,
                               const size_t required)
        : storage(access), doc(document), requiredBytes(required) {}

    StorageStageResult WriteCandidate(const char* path) {
        StorageStageResult stage{};
        if (requiredBytes == 0U || requiredBytes >= SETTINGS_STORE_MAX_FILE_SIZE_BYTES) {
            stage.failure = StorageStageFailure::TooLarge;
            return stage;
        }
#ifdef ARDUINO
        const int file = OpenLittleFsForWrite(path, storage);
        if (file < 0) {
            stage.failure = StorageStageFailure::Open;
            return stage;
        }
        BufferedHashingPrint writer(file, storage);
        const size_t written = serializeJson(doc, writer);
        const bool bufferedOk = writer.FlushBuffered();
        const bool syncOk = FlushLittleFsFile(file, storage);
        const bool closeOk = CloseLittleFsFile(file, storage);
        stage.bytes = written;
        stage.hash = writer.hash;
        if (!syncOk || !closeOk || !bufferedOk || writer.shortWrite) {
            stage.failure = StorageStageFailure::Write;
            stage.removeCandidate = true;
            stage.confirmedFailure = true;
            return stage;
        }
        if (writer.bytesWritten != written || written != requiredBytes) {
            stage.failure = StorageStageFailure::Incomplete;
            stage.removeCandidate = true;
            return stage;
        }
#else
        if (!EnsureParentDirsExistWithAccess(path, storage)) {
            stage.failure = StorageStageFailure::Prepare;
            return stage;
        }
        FILE* file = OpenStdioFile(path, "wb", storage);
        if (file == nullptr) {
            stage.failure = StorageStageFailure::Open;
            return stage;
        }
        HashingFileWriter writer(file, storage);
        const size_t written = serializeJson(doc, writer);
        const bool flushed = FlushStdioFile(file, storage);
        const bool closed = CloseStdioFile(file, storage);
        stage.bytes = written;
        stage.hash = writer.hash;
        if (writer.shortWrite || !flushed || !closed) {
            stage.failure = StorageStageFailure::Write;
            stage.removeCandidate = true;
            stage.confirmedFailure = true;
            return stage;
        }
        if (writer.bytesWritten != written || written != requiredBytes) {
            stage.failure = StorageStageFailure::Incomplete;
            stage.removeCandidate = true;
            return stage;
        }
#endif
        if (stage.bytes == 0U) {
            stage.failure = StorageStageFailure::Empty;
            stage.removeCandidate = true;
        }
        return stage;
    }

    StorageVerifyResult VerifyCandidate(const char* path, const uint32_t hash,
                                        const size_t bytes) {
        StorageVerifyResult check{};
        uint32_t actualHash = 0U;
        size_t actualBytes = 0U;
        auto evidence = SettingsStore::StorageFailureEvidence::Unconfirmed;
#ifdef ARDUINO
        check.matches = TryVerifyTmpFileHashLittleFs(
            path, hash, bytes, actualHash, actualBytes, evidence, storage);
#else
        check.matches = TryVerifyTmpFileHashStdio(
            path, hash, bytes, actualHash, actualBytes, evidence, storage);
#endif
        check.confirmedFailure = evidence == SettingsStore::StorageFailureEvidence::Confirmed;
        check.actualBytes = actualBytes;
        check.actualHash = actualHash;
        return check;
    }

    void OnVerifyFailure(const uint8_t attempt, const uint32_t hash,
                         const size_t bytes, const StorageVerifyResult& check) {
        fxc::Warn(
            "settings verify failed: attempt=%u/%u expectedBytes=%u actualBytes=%u expectedHash=%08x actualHash=%08x",
            static_cast<unsigned>(attempt + 1U), 2U, static_cast<unsigned>(bytes),
            static_cast<unsigned>(check.actualBytes), static_cast<unsigned>(hash),
            static_cast<unsigned>(check.actualHash));
    }
    void OnVerifyRetry(const uint8_t attempt, const uint32_t hash, const size_t bytes) {
        fxc::Warn("settings verify ok after retry: attempt=%u/%u bytes=%u hash=%08x",
                  static_cast<unsigned>(attempt + 1U), 2U,
                  static_cast<unsigned>(bytes), static_cast<unsigned>(hash));
    }
    bool Exists(const char* path) {
#ifdef ARDUINO
        return LittleFsPathExists(path, storage);
#else
        return StdioPathExists(path, storage);
#endif
    }
    bool Remove(const char* path) {
#ifdef ARDUINO
        return RemoveLittleFsPath(path, storage);
#else
        return RemoveStdioPath(path, storage);
#endif
    }
    bool Rename(const char* from, const char* to) {
#ifdef ARDUINO
        return RenameLittleFsPath(from, to, storage);
#else
        return RenameStdioPath(from, to, storage);
#endif
    }
    void RemoveOldBackup(const char* path) {
#ifdef ARDUINO
        if (Exists(path)) (void)Remove(path);
#else
        (void)Remove(path);
#endif
    }
    void RestoreBackup(const char* from, const char* to) {
#ifdef ARDUINO
        if (Exists(from)) (void)Rename(from, to);
#else
        (void)Rename(from, to);
#endif
    }
    bool DefinitelyMissing(const char* path) {
        return ProbePathWithAccess(path, storage) == SettingsPathState::Missing;
    }
    void SetCandidatePath(const char* path) {
        storage.staging = storage.Role(path);
    }

 private:
    SaveAccess& storage;
    JsonDocument& doc;
    size_t requiredBytes;
};

struct SettingsSaveTotalGuard {
    // Verification alone cannot certify a persisted save total.
    JsonDocument& doc;
    bool hadKey = false;
    uint32_t oldValue = 0;
    bool committed = false;

    explicit SettingsSaveTotalGuard(JsonDocument& d)
        : doc(d) {
        hadKey = doc.containsKey(SETTINGS_SAVE_TOTAL_KEY);
        oldValue = doc[SETTINGS_SAVE_TOTAL_KEY] | 0U;

        uint32_t newValue = oldValue;
        if (newValue != UINT32_MAX) {
            ++newValue;
        }
        doc[SETTINGS_SAVE_TOTAL_KEY] = newValue;
    }

    void Commit() {
        committed = true;
    }

    ~SettingsSaveTotalGuard() {
        if (committed) {
            return;
        }

        if (hadKey) {
            doc[SETTINGS_SAVE_TOTAL_KEY] = oldValue;
        } else {
            (void)doc.remove(SETTINGS_SAVE_TOTAL_KEY);
        }
    }
};

} // namespace

void SettingsStore::PrepareDocumentForPersistence() {
    SettingsScrubStats scrubStats;
    const bool scrubbed = ScrubBadPrintableStrings(m_doc, &scrubStats);
    if (scrubbed) {
        fxc::Warn("settings: scrubbed before save: removed_keys=%u nulled_array=%u",
                  static_cast<unsigned>(scrubStats.removedObjectKeys),
                  static_cast<unsigned>(scrubStats.nulledArrayElements));
    }
    if (m_cfg.scrubFunc) {
        (void)m_cfg.scrubFunc(m_doc, nullptr);
    }
    (void)NormalizeTopLevelObjectKeysUppercase(m_doc);
}

bool SettingsStore::SaveImpl() {
    if (++m_saveOperationGeneration == 0U) ++m_saveOperationGeneration;
    SaveAccess storage{m_beforeStorageAccessCb, m_afterStorageAccessCb,
                       m_saveOperationCb, m_saveOperationGeneration, m_path};
    NotifyBeforePersistence();
    PrepareDocumentForPersistence();

#ifdef ARDUINO
    if (m_disabled) {
        if (m_lastError != SettingsStoreError::Unsupported) {
            SetError(SettingsStoreError::Unsupported, "settings disabled; save skipped");
        }
        return false;
    }
    if (!m_mounted) {
        if (!MountLittleFsForSave(storage)) {
            SetError(SettingsStoreError::MountFailed,
                     "LittleFS mount failed; save skipped");
            return false;
        }
        m_mounted = true;
    }
#endif

    char retainedTmpPath[SETTINGS_STORE_PATH_CAPACITY] = {};
    char retryPath[SETTINGS_STORE_PATH_CAPACITY] = {};
    char backupPath[SETTINGS_STORE_PATH_CAPACITY] = {};
    if (!MakeDerivedPath(retainedTmpPath, sizeof(retainedTmpPath), m_path, ".tmp") ||
        !MakeDerivedPath(backupPath, sizeof(backupPath), m_path, ".bak")) {
        SetError(SettingsStoreError::Unsupported, "settings path too long for tmp/bak");
        return false;
    }
    const bool preservePending = ProbePathWithAccess(
        retainedTmpPath, storage) != SettingsPathState::Missing;
    if (preservePending &&
        !MakeDerivedPath(retryPath, sizeof(retryPath), m_path, ".retry")) {
        SetError(SettingsStoreError::Unsupported, "settings path too long for retry scratch");
        return false;
    }
    const char* candidate = preservePending ? retryPath : retainedTmpPath;
    storage.staging = storage.Role(candidate);
    SettingsSaveTotalGuard saveTotalGuard(m_doc);
    const size_t required = measureJson(m_doc);

    SettingsSaveTransactionOps ops(storage, m_doc, required);
    const StorageTransactionPlan plan{
        m_path, retainedTmpPath, backupPath, candidate, preservePending,
        preservePending && m_recoveryResetReplacement, m_cfg.verifyWrites};
    const StorageTransactionResult result = RunStorageTransaction(plan, ops);
    if (!result) {
        switch (result.failure) {
            case StorageTransactionFailure::InvalidPlan:
                SetError(SettingsStoreError::Unsupported, "invalid settings save paths");
                break;
            case StorageTransactionFailure::StageWrite:
                switch (result.stageFailure) {
                    case StorageStageFailure::Prepare:
                        SetError(SettingsStoreError::OpenWriteFailed, "mkdir failed");
                        break;
                    case StorageStageFailure::Open:
                        SetError(SettingsStoreError::OpenWriteFailed, "open(write tmp) failed");
                        break;
                    case StorageStageFailure::Write:
                        SetError(SettingsStoreError::WriteFailed,
                                 "incomplete settings write/serialization",
                                 StorageFailureEvidence::Confirmed);
                        break;
                    case StorageStageFailure::Incomplete:
                        SetError(SettingsStoreError::SerializeFailed,
                                 "incomplete settings write/serialization");
                        break;
                    case StorageStageFailure::Empty:
                        SetError(SettingsStoreError::SerializeFailed,
                                 "serialize/write produced 0 bytes");
                        break;
                    case StorageStageFailure::TooLarge:
                    case StorageStageFailure::None:
                    default:
                        SetError(SettingsStoreError::SerializeFailed, "settings JSON too large");
                        break;
                }
                break;
            case StorageTransactionFailure::Verification:
                fxc::Error("settings verify failed after %u attempts; save aborted", 2U);
                SetError(SettingsStoreError::VerifyFailed,
                         "verify tmp file failed (hash/size mismatch or read failed)",
                         result.confirmedFailure ? StorageFailureEvidence::Confirmed
                                                 : StorageFailureEvidence::Unconfirmed);
                break;
            case StorageTransactionFailure::PendingReplacement:
                SetError(SettingsStoreError::WriteFailed, "reset pending replacement failed");
                break;
            case StorageTransactionFailure::BackupRotation:
                SetError(SettingsStoreError::WriteFailed, "rename main->bak failed");
                break;
            case StorageTransactionFailure::Promotion:
                SetError(SettingsStoreError::WriteFailed, "rename tmp->main failed");
                break;
            case StorageTransactionFailure::PendingCleanup:
                SetError(SettingsStoreError::WriteFailed,
                         "new primary saved but old pending removal failed");
                break;
            case StorageTransactionFailure::None:
                break;
        }
        return false;
    }
    saveTotalGuard.Commit();
    m_lastSaveSizeBytes = result.bytes;
    ++m_saveCount;
    const uint32_t totalSaves = m_doc[SETTINGS_SAVE_TOTAL_KEY] | 0U;
    fxc::Trace("settings saved: bytes=%u saves_since_boot=%u saves_total=%u%s",
               static_cast<unsigned>(result.bytes), static_cast<unsigned>(m_saveCount),
               static_cast<unsigned>(totalSaves), result.verified ? " (verified)" : "");
    return true;
}

} // namespace fxc
