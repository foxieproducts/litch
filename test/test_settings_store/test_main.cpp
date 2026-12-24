#ifdef main
#undef main
#define SETTINGS_STORE_AGGREGATE_ENTRY 1
#endif

#define main test_settings_store_upstream_main
#include "../../lib/cortex/tests/test_settings_store/test_main.cpp"
#undef main

#include <filesystem>

// Independent sanitation must preserve intentional omissions in the selected game record.
static void CheckUnrelatedScrubPreservesGameOmissions() {
    char directory[] = "/tmp/cortex-scrub-omission-XXXXXX";
    const bool created = ::mkdtemp(directory) != nullptr;
    Check(created, "create unrelated-scrub omission fixture");
    if (!created) return;
    const std::string path = std::string(directory) + "/settings.json";
    settings_store_scoped_recovery_test::WriteFile(path.c_str(), R"probe({"VS_CPU_LEVEL":0,"TIMER":0,"GAME_FIRST_PLAYER":1,"BOARD_ROTATE":false,"GAME_ACCEPTED_PLAY":true,"GAME_FEN":"rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1","GAME_MOVED_SQUARES":"0000000000000000","GAME_UNDO_BASE_FEN":"rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1","GAME_UNDO_BASE_MOVED_SQUARES":"0000000000000000","GAME_VARIANT_V1":"0100ff00000000ffff00","GAME_CLOCK_V1":[1,3,7,0,0,0,0,0,0,0,2],"GAME_HISTORY_V1":[1,"00000000000000000000000000000002","0000000000000001",0,0,0,2,0,0],"SETTINGS_SAVE_TOTAL":5,"UNRELATED_TEXT":"bad\u0000text"})probe");
    settings_store_scoped_recovery_test::WriteFile((path + ".bak").c_str(), R"probe({"VS_CPU_LEVEL":0,"TIMER":0,"GAME_FIRST_PLAYER":1,"BOARD_ROTATE":false,"GAME_ACCEPTED_PLAY":true,"GAME_FEN":"rnbqkbnr/pppppppp/8/8/4P3/8/PPPP1PPP/RNBQKBNR b KQkq e3 0 1","GAME_MOVED_SQUARES":"0010001010001000","GAME_UNDO_BASE_FEN":"rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1","GAME_UNDO_BASE_MOVED_SQUARES":"0000000000000000","GAME_UNDO_HISTORY":"005000ff003424","GAME_VARIANT_V1":"0101ff00000000ffff00","GAME_CLOCK_V1":[1,3,6,0,0,0,0,1,0,0,2],"GAME_HISTORY_V1":[1,"00000000000000000000000000000001","0000000000000004",1,0,0,2,0,0],"SETTINGS_SAVE_TOTAL":4,"CURRENT_GAME_LOG_V2":[2,1,2,164,3395820480,"00000000000000000000000000000001","0000000000000004",1,1],"UNRELATED_TEXT":"repaired"})probe");
    const std::string rawPrimary = ReadFileToString(path.c_str());
    const std::string rawBackup = ReadFileToString((path + ".bak").c_str());
    {
        fxc::SettingsStoreConfig config;
        config.path = path.c_str();
        fxc::SettingsStore store(config); // No migration: only the real generic scrub can trigger recovery.
        const bool loaded = store.Load();
        Check(loaded, "unrelated genuine text scrub retains a usable selected document");
        Check(std::strcmp(store.ReadValue("UNRELATED_TEXT", ""), "repaired") == 0,
              "unrelated corrupt text recovers from its validated backup value");
        Check(store.Doc()["GAME_ACCEPTED_PLAY"].as<bool>() &&
                  std::strcmp(store.Doc()["GAME_HISTORY_V1"][1U] | "", "00000000000000000000000000000002") == 0 &&
                  store.Doc()["GAME_HISTORY_V1"][3U] == 0U,
              "unrelated text repair retains selected zero-ply game identity and accepted provenance");
        const bool undoPresent = store.Doc().containsKey("GAME_UNDO_HISTORY");
        std::printf("SCRUB_OMISSION_PROBE load=%u undo_present=%u undo=%s text=%s game_id=%s ply=%u\n",
            loaded, undoPresent, store.Doc()["GAME_UNDO_HISTORY"] | "",
            store.ReadValue("UNRELATED_TEXT", ""), store.Doc()["GAME_HISTORY_V1"][1U] | "",
            store.Doc()["GAME_HISTORY_V1"][3U].as<unsigned>());
        Check(!undoPresent,
              "unrelated genuine scrub must not resurrect intentionally absent GAME_UNDO_HISTORY");
        Check(ReadFileToString(path.c_str()) == rawPrimary &&
                  ReadFileToString((path + ".bak").c_str()) == rawBackup,
              "unrelated scrub probe preserves both raw sources before a verified repair save");
    }
    std::filesystem::remove_all(directory);
}

namespace settings_store_delete_regression_test {

namespace fs = std::filesystem;

constexpr const char* DELETE_PATH =
    "test_settings_store_delete_success.json";
constexpr const char* DELETE_FAILURE_PATH =
    "test_settings_store_delete_failure.json";

void Cleanup(const char* const path) {
    std::error_code error;
    (void)fs::remove_all(path, error);
    (void)fs::remove_all(std::string(path) + ".tmp", error);
    (void)fs::remove_all(std::string(path) + ".bak", error);
}

bool WriteFile(const std::string& path, const char* const contents) {
    std::FILE* const file = std::fopen(path.c_str(), "wb");
    if (file == nullptr) {
        return false;
    }
    const size_t size = std::strlen(contents);
    const bool written = std::fwrite(contents, 1U, size, file) == size;
    (void)std::fclose(file);
    return written;
}

int Run() {
    fxc::test_support::TestResults results("SETTINGS_STORE_DELETE");
    results.Start();

    Cleanup(DELETE_PATH);
    const std::string tmpPath = std::string(DELETE_PATH) + ".tmp";
    const std::string backupPath = std::string(DELETE_PATH) + ".bak";
    results.Check(WriteFile(DELETE_PATH, R"({"PRIMARY":1})"),
                  "delete fixture creates primary artifact");
    results.Check(WriteFile(tmpPath, R"({"TMP":1})"),
                  "delete fixture creates tmp artifact");
    results.Check(WriteFile(backupPath, R"({"BACKUP":1})"),
                  "delete fixture creates backup artifact");

    fxc::SettingsStoreConfig config;
    config.path = DELETE_PATH;
    fxc::SettingsStore store(config);
    store.Doc()["RAM_SENTINEL"] = 73U;

    results.Check(store.DeleteFile(),
                  "DeleteFile succeeds after removing every artifact");
    results.Check(!fs::exists(DELETE_PATH) &&
                      !fs::exists(tmpPath) &&
                      !fs::exists(backupPath),
                  "successful DeleteFile removes primary, tmp, and backup");
    results.Check(store.ReadValue("RAM_SENTINEL", 0U) == 0U,
                  "successful DeleteFile clears the in-memory document");

    Cleanup(DELETE_PATH);

    Cleanup(DELETE_FAILURE_PATH);
    const std::string failureTmpPath =
        std::string(DELETE_FAILURE_PATH) + ".tmp";
    const std::string failureBackupPath =
        std::string(DELETE_FAILURE_PATH) + ".bak";
    const std::string backupBlockerPath = failureBackupPath + "/blocker";
    results.Check(WriteFile(DELETE_FAILURE_PATH, R"({"PRIMARY":2})"),
                  "failed-delete fixture creates primary artifact");
    results.Check(WriteFile(failureTmpPath, R"({"TMP":2})"),
                  "failed-delete fixture creates tmp artifact");
    std::error_code directoryError;
    results.Check(fs::create_directory(failureBackupPath, directoryError),
                  "failed-delete fixture creates backup directory");
    results.Check(WriteFile(backupBlockerPath, "block deletion"),
                  "failed-delete fixture makes backup removal fail");

    fxc::SettingsStoreConfig failureConfig;
    failureConfig.path = DELETE_FAILURE_PATH;
    fxc::SettingsStore failureStore(failureConfig);
    failureStore.Doc()["RAM_SENTINEL"] = 91U;

    results.Check(!failureStore.DeleteFile(),
                  "DeleteFile reports a surviving backup artifact");
    results.Check(failureStore.GetLastError() ==
                      fxc::SettingsStoreError::DeleteFailed,
                  "backup removal failure reports DeleteFailed");
    results.Check(failureStore.ReadValue("RAM_SENTINEL", 0U) == 91U,
                  "failed DeleteFile retains the in-memory document");
    results.Check(fs::exists(failureBackupPath),
                  "failed DeleteFile does not claim a surviving backup is gone");

    Cleanup(DELETE_FAILURE_PATH);
    return results.Finish();
}

} // namespace settings_store_delete_regression_test

namespace settings_store_admission_regression_test {
int Run() {
    fxc::test_support::TestResults results("SETTINGS_STORE_ADMISSION");
    results.Start();
    fxc::ScopedMillisProviderOverride clock(&fxc::ManualMillisProvider);
    fxc::ManualMillis::SetNowMs(0U);
    fxc::SettingsStoreConfig config;
    config.path = "build/t_admission.json";
    config.allowSynchronousDeferredSaves = false;
    config.mustSaveDelayMs = 100U;
    config.deferredSaveDelayMs = 50U;
    fxc::SettingsStore store(config);
    using Admission = fxc::SettingsStore::AsyncSaveAdmission;
    auto admission = Admission::Deferred;
    uint32_t requests = 0U, queued = 0U;
    store.SetAsyncSaveAdmissionCallback([&](const JsonDocument& doc) {
        ++requests;
        if (admission == Admission::Accepted) { queued = doc["VALUE"] | 0U; }
        return admission;
    });
    store.Doc()["VALUE"] = 7U;
    store.ArmPersistenceGuard();
    results.Check(store.HasAsyncSaveRequestCallback() && !store.SaveNow(),
                  "deferred callback is asynchronous but does not fabricate acceptance");
    results.Check(store.GetErrorCount() == 0U && store.GetLastError() == fxc::SettingsStoreError::None &&
                  store.GetSaveCount() == 0U && store.IsPersistenceGuardArmed(),
                  "initial deferral retains the guard without manufacturing error or durability");
    fxc::ManualMillis::SetNowMs(99U); store.Update();
    results.Check(requests == 1U, "deferred explicit SaveNow retains a normal must-save request");
    fxc::ManualMillis::SetNowMs(100U); store.Update();
    results.Check(requests == 2U && store.GetErrorCount() == 0U,
                  "a due source Update retries deferred admission without a failure");
    admission = Admission::Accepted; store.Update();
    results.Check(queued == 7U && !store.IsPersistenceGuardArmed() && store.GetSaveCount() == 0U,
                  "later acceptance clears pending intent but is not durable completion");
    const auto acceptedRequests = requests; store.Update();
    results.Check(requests == acceptedRequests, "accepted request clears both deferred tiers");

    store.ReportAsyncSaveFailure(fxc::SettingsStoreError::VerifyFailed);
    const auto priorErrors = store.GetErrorCount();
    admission = Admission::Deferred;
    store.Doc()["VALUE"] = 8U; store.MarkDirty();
    fxc::ManualMillis::SetNowMs(150U); store.Update();
    results.Check(!store.SaveNow() && store.GetErrorCount() == priorErrors &&
                  store.GetLastError() == fxc::SettingsStoreError::VerifyFailed,
                  "temporary deferral preserves a real prior verification failure");
    admission = Admission::Rejected;
    results.Check(!store.SaveNow() && store.GetErrorCount() == priorErrors + 1U &&
                  store.GetLastError() == fxc::SettingsStoreError::AdmissionRejected,
                  "definitive rejection still reports a new failure");
    store.SetAsyncSaveRequestCallback([](const JsonDocument&) { return false; });
    results.Check(!store.SaveNow() && store.GetErrorCount() == priorErrors + 2U,
                  "legacy bool false replaces typed callback and retains rejection semantics");
    store.SetAsyncSaveRequestCallback([](const JsonDocument&) { return true; });
    results.Check(store.SaveNow() && store.GetLastError() == fxc::SettingsStoreError::AdmissionRejected,
                  "legacy acceptance still cannot erase a durability error");
    store.ReportAsyncSaveSuccess(100U, 1U);
    results.Check(store.GetLastError() == fxc::SettingsStoreError::None,
                  "only confirmed completion clears the outstanding asynchronous error");
    store.SetAsyncSaveAdmissionCallback(nullptr);
    results.Check(!store.HasAsyncSaveRequestCallback(), "clearing typed callback also replaces the legacy owner");
    return results.Finish();
}
} // namespace settings_store_admission_regression_test


namespace settings_readonly_diagnostic_test {
int Run() {
    using namespace settings_store_delete_regression_test;
    int failures = 0;
    const char* path = "test_settings_primary_readonly.json";
    Cleanup(path);
    const std::string bytes = "{\"VALUE\":7,\"FEN\":\"preserved\"} \n\t";
    auto hash = [](const std::string& value) {
        uint32_t result = 2166136261U;
        for (const unsigned char byte : value) { result ^= byte; result *= 16777619U; }
        return result;
    };
    fxc::SettingsStoreConfig config; config.path = path;
    fxc::SettingsStore reader(config);
    size_t actual = 0U; uint32_t fnv = 0U;
    const auto check = [&](bool ok, const char* message) {
        if (!ok) { ++failures; std::printf("[FAIL] %s\n", message); }
    };
    check(WriteFile(path, bytes.c_str()), "seed primary bytes with trailing whitespace");
    check(reader.ReadPrimaryForDiagnostics(actual, fnv) && actual == bytes.size() &&
              fnv == hash(bytes) && reader.Doc()["VALUE"] == 7U &&
              reader.GetSaveCount() == 0U && reader.GetErrorCount() == 0U,
          "readonly production reader consumes exact EOF/hash without saving or changing store health");
    const std::string large = "{\"PAYLOAD\":\"" + std::string(1300U, 'q') + "\"}";
    unsigned acquired = 0U, released = 0U;
    reader.SetStorageAccessCallbacks([&] { ++acquired; }, [&] { ++released; });
    check(WriteFile(path, large.c_str()) && reader.ReadPrimaryForDiagnostics(actual, fnv) &&
              actual == large.size() && fnv == hash(large) && acquired == released && acquired >= 6U,
          "readonly production reader hands off and reacquires balanced storage leases between bounded chunks");
    reader.SetStorageAccessCallbacks(nullptr, nullptr);
    check(WriteFile(path, "{bad") && WriteFile(std::string(path)+".bak", "{\"VALUE\":99}"),
          "seed corrupt primary and a valid alternate");
    check(!reader.ReadPrimaryForDiagnostics(actual, fnv) && actual == 4U &&
              fnv == hash("{bad") && !reader.Doc().containsKey("VALUE") &&
              reader.GetSaveCount() == 0U && reader.GetErrorCount() == 0U,
          "readonly diagnostic rejects corrupt primary without fallback, repair, save or live error mutation");
    std::FILE* file = std::fopen(path, "rb"); char retained[4]{};
    check(file != nullptr && std::fread(retained, 1U, 4U, file) == 4U &&
              std::memcmp(retained, "{bad", 4U) == 0,
          "corrupt primary remains byte exact despite valid backup");
    if (file != nullptr) std::fclose(file);
    check(WriteFile(path, "[1,2,3]") && !reader.ReadPrimaryForDiagnostics(actual, fnv),
          "nonobject primary is not validated as settings");
    Cleanup(path);
    check(!reader.ReadPrimaryForDiagnostics(actual, fnv) && actual == 0U &&
              !std::filesystem::exists(path), "missing primary is not created or formatted");
    std::puts("[SETTINGS_READONLY_DIAGNOSTIC] exact bytes/hash, corruption, missing, no writes");
    return failures == 0 ? 0 : 1;
}
}

#ifdef SETTINGS_STORE_AGGREGATE_ENTRY
int test_settings_store_main() {
#else
int main() {
#endif
    const int upstream = test_settings_store_upstream_main();
    fxc::test_support::TestResults gameResults("LITCH_GAME_SETTINGS_RECOVERY");
    g_results = &gameResults;
    gameResults.Start();
    CheckUnrelatedScrubPreservesGameOmissions();
    g_results = nullptr;
    const int regression = settings_store_delete_regression_test::Run();
    const int admission = settings_store_admission_regression_test::Run();
    const int readonly = settings_readonly_diagnostic_test::Run();
    return gameResults.Finish() != 0 || upstream != 0 || regression != 0 || admission != 0 || readonly != 0 ? 1 : 0;
}
