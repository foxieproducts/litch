#include "firmware/ota_platform_adapter.hpp"

#include <cstddef>
#include <cstdint>

#include "hardware/rmt_flash_arbiter.hpp"
#include "firmware/ota_runtime_evidence_internal.hpp"
#include "modules/ota_slot_policy.hpp"

#if defined(ARDUINO) && defined(LITCH_ESP32S3)
#include <Update.h>
#include <esp_ota_ops.h>
#include <esp_partition.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#endif

namespace firmware {
namespace {

#if defined(ARDUINO) && defined(LITCH_ESP32S3)

constexpr uint16_t ESP32S3_IMAGE_CHIP_ID = 9U;
constexpr uint32_t FLASH_ACQUIRE_TIMEOUT_MS = 5000U;

bool AcquireFlash(hardware::RmtFlashArbiter& arbiter,
                  const TickType_t timeout = pdMS_TO_TICKS(FLASH_ACQUIRE_TIMEOUT_MS)) {
    const TickType_t started = xTaskGetTickCount();
    arbiter.RequestFlash();
    while (!arbiter.TryBeginRequestedFlash()) {
        if (static_cast<TickType_t>(xTaskGetTickCount() - started) >= timeout) {
            arbiter.CancelFlashRequest();
            return false;
        }
        vTaskDelay(pdMS_TO_TICKS(1U));
    }
    return true;
}

class Esp32S3OtaPlatformAdapter final : public modules::OtaPlatformAdapter {
  public:
    explicit Esp32S3OtaPlatformAdapter(hardware::RmtFlashArbiter& arbiter)
        : m_arbiter(arbiter),
          m_transaction({this,
                         ESP32S3_IMAGE_CHIP_ID,
                         &Acquire,
                         &Release,
                         &RunningImageCanBeReplaced,
                         &CaptureTarget,
                         &UpdateBegin,
                         &UpdateWrite,
                         &TargetCanBeActivated,
                         &UpdateEnd,
                         &UpdateAbort,
                         &ReadTarget,
                         &ResumeBegin}) {}

    modules::OtaPlatformAdapter& Adapter() { return *this; }

    bool Begin(const uint32_t expectedSize) override {
        const uint32_t attempt = m_admission.attempt + 1U;
        m_admission = {};
        m_admission.attempt = attempt == 0U ? 1U : attempt;
        ota_evidence_internal::RecordAdmission(m_admission);
        const bool begun = m_transaction.Begin(expectedSize);
        if (begun) {
            m_admission.source = m_source.running;
            m_admission.target = m_target;
            m_admission.sourceSequence = m_source.selectedSequence;
            m_admission.expectedSequence = m_expectedSequence;
        }
        PublishAdmission(begun ? modules::OtaAdmissionPhase::Receiving
                               : modules::OtaAdmissionPhase::Failed);
        return begun;
    }

    bool Resume(const uint32_t expectedSize, const modules::OtaResumeOffer& offer,
                uint32_t& crcState) override {
        return ResumeWithScratch(expectedSize, offer, crcState, nullptr, 0U);
    }

    bool ResumeWithScratch(const uint32_t expectedSize,
                           const modules::OtaResumeOffer& offer,
                           uint32_t& crcState,
                           uint8_t* const scratch,
                           const size_t scratchBytes) override {
        const uint32_t attempt = m_admission.attempt + 1U;
        m_admission = {};
        m_admission.attempt = attempt == 0U ? 1U : attempt;
        ota_evidence_internal::RecordAdmission(m_admission);
        // Source verification is fresh even after a panic has discarded all
        // RAM. The prefix budget starts after that existing verifier returns.
        m_resumeInProgress = true;
        const bool begun = m_transaction.ResumeWithScratch(
            expectedSize, offer, crcState, scratch, scratchBytes);
        m_resumeInProgress = false;
        if (begun) {
            m_admission.source = m_source.running;
            m_admission.target = m_target;
            m_admission.sourceSequence = m_source.selectedSequence;
            m_admission.expectedSequence = m_expectedSequence;
        }
        PublishAdmission(begun ? modules::OtaAdmissionPhase::Receiving
                               : modules::OtaAdmissionPhase::Failed);
        return begun;
    }

    bool Write(const uint8_t* data, const size_t len) override {
        const bool written = m_transaction.Write(data, len);
        if (!written) PublishAdmission(modules::OtaAdmissionPhase::Failed);
        return written;
    }

    bool End() override {
        const bool ended = m_transaction.End();
        PublishAdmission(ended ? modules::OtaAdmissionPhase::Activated
                               : modules::OtaAdmissionPhase::Failed);
        return ended;
    }

    void Abort() override {
        const bool owned = m_transaction.IsActive();
        m_transaction.Abort();
        if (owned) {
            PublishAdmission(m_transaction.IsActive()
                                 ? modules::OtaAdmissionPhase::Failed
                                 : modules::OtaAdmissionPhase::Aborted);
        }
    }

    bool ReadAdmissionEvidence(modules::OtaAdmissionEvidence& out) const override {
        return ota_evidence_internal::CopyAdmission(out);
    }

    bool ReadBootEvidence(modules::OtaBootEvidence& out) const override {
        return CopyEsp32OtaBootEvidence(out);
    }

  private:
    void PublishAdmission(const modules::OtaAdmissionPhase phase) {
        m_admission.phase = phase;
        ota_evidence_internal::RecordAdmission(m_admission);
    }

    bool ReadObservedSnapshot(modules::OtaPostBootSnapshot& out) {
        m_publishSnapshot = true;
        m_snapshotAvailable = ReadEsp32OtaBootSnapshotWithFlashLease(out);
        m_observedStamp = ota_evidence_internal::CaptureStamp();
        if (m_snapshotAvailable) m_observedSnapshot = out;
        return m_snapshotAvailable;
    }

    static Esp32S3OtaPlatformAdapter& Self(void* const context) {
        return *static_cast<Esp32S3OtaPlatformAdapter*>(context);
    }

    static bool Acquire(void* const context) {
        auto& self = Self(context);
        TickType_t timeout = pdMS_TO_TICKS(FLASH_ACQUIRE_TIMEOUT_MS);
        if (self.m_resumeInProgress) {
            const TickType_t budget = pdMS_TO_TICKS(2500U);
            const TickType_t elapsed = static_cast<TickType_t>(xTaskGetTickCount() - self.m_resumeStarted);
            if (elapsed >= budget) return false;
            timeout = budget - elapsed;
        }
        if (AcquireFlash(self.m_arbiter, timeout)) return true;
        ota_evidence_internal::InvalidateSnapshot();
        return false;
    }

    static void Release(void* const context) {
        auto& self = Self(context);
        self.m_arbiter.EndFlash();
        if (self.m_publishSnapshot) {
            ota_evidence_internal::RecordSnapshot(
                self.m_snapshotAvailable ? &self.m_observedSnapshot : nullptr,
                self.m_observedStamp);
            self.m_publishSnapshot = false;
        }
    }

    static bool RunningImageCanBeReplaced(void* context) {
        auto& self = Self(context);
        self.m_sourceVerified = VerifyEsp32OtaUpdateSource(self.m_source);
        if (self.m_sourceVerified && self.m_resumeInProgress) {
            self.m_resumeStarted = xTaskGetTickCount();
        }
        return self.m_sourceVerified;
    }

    static bool CaptureTarget(
        void* context,
        const uint32_t expectedSize,
        modules::OtaPostBootSlotIdentity& outTarget) {
        auto& self = Self(context);
        modules::OtaPostBootSnapshot fresh;
        if (!self.m_sourceVerified || !self.ReadObservedSnapshot(fresh) ||
            !modules::OtaPostBootSnapshotsMatch(self.m_source, fresh)) {
            return false;
        }
        const esp_partition_t* const target =
            esp_ota_get_next_update_partition(nullptr);
        const esp_partition_t* const running =
            esp_ota_get_running_partition();
        if (target == nullptr || running == nullptr ||
            target->type != ESP_PARTITION_TYPE_APP ||
            running->type != ESP_PARTITION_TYPE_APP ||
            target->address == 0U || running->address == 0U ||
            target->address == running->address ||
            expectedSize == 0U || expectedSize > target->size ||
            !modules::IsRollbackPreservingOtaRoute(
                running->subtype, target->subtype)) {
            return false;
        }
        // Pinned IDF chooses the first sequence >= the active one with the
        // target's parity. For this verified opposite-slot route that is the
        // next sequence. Keep the checked mapping explicit and reject wrap.
        if (fresh.selectedSequence >= UINT32_MAX - 2U) return false;
        uint32_t expectedSequence = fresh.selectedSequence + 1U;
        const uint32_t targetIndex = target->subtype - modules::OTA_SLOT_0_SUBTYPE;
        if ((expectedSequence - 1U) % 2U != targetIndex) ++expectedSequence;
        outTarget.address = target->address;
        outTarget.subtype = target->subtype;
        self.m_target = outTarget;
        self.m_expectedSequence = expectedSequence;
        return true;
    }

    static bool IsCurrentTarget(Esp32S3OtaPlatformAdapter& self,
                                const modules::OtaPostBootSlotIdentity& identity,
                                const esp_partition_t*& target) {
        target = esp_ota_get_next_update_partition(nullptr);
        const auto* running = esp_ota_get_running_partition();
        return target && running && target->type == ESP_PARTITION_TYPE_APP &&
               running->type == ESP_PARTITION_TYPE_APP &&
               target->address == identity.address && target->subtype == identity.subtype &&
               identity.address == self.m_target.address &&
               identity.subtype == self.m_target.subtype && target->address != running->address &&
               !target->encrypted && target->erase_size == modules::OTA_RESUME_ALIGNMENT &&
               target->address % modules::OTA_RESUME_ALIGNMENT == 0U &&
               target->size % modules::OTA_RESUME_ALIGNMENT == 0U &&
               modules::IsRollbackPreservingOtaRoute(running->subtype, target->subtype);
    }

    static bool ReadTarget(void* context, const modules::OtaPostBootSlotIdentity& identity,
                           const uint32_t offset, uint8_t* out, const size_t len, const bool raw) {
        auto& self = Self(context);
        const esp_partition_t* target = nullptr;
        if (!self.m_sourceVerified || !IsCurrentTarget(self, identity, target) ||
            !out || offset > target->size || len > target->size - offset) return false;
        return (raw ? esp_partition_read_raw(target, offset, out, len)
                    : esp_partition_read(target, offset, out, len)) == ESP_OK;
    }

    static bool ResumeBegin(void* context, const modules::OtaPostBootSlotIdentity& identity,
                            const modules::OtaResumeOffer& offer) {
        auto& self = Self(context);
        const esp_partition_t* target = nullptr;
        modules::OtaPostBootSnapshot fresh;
        uint8_t erased[modules::OTA_RESUME_HEADER_BYTES];
        if (!self.m_sourceVerified || !IsCurrentTarget(self, identity, target) ||
            offer.offset > target->size || !self.ReadObservedSnapshot(fresh) ||
            !modules::OtaPostBootSnapshotsMatch(self.m_source, fresh) ||
            esp_partition_read_raw(target, 0U, erased, sizeof(erased)) != ESP_OK) return false;
        for (uint8_t byte : erased) if (byte != 0xFFU) return false;
        if (esp_ota_resume(target, OTA_WITH_SEQUENTIAL_WRITES, offer.offset,
                           &self.m_resumeHandle) != ESP_OK) return false;
        self.m_resumeHeader = offer.header;
        self.m_resumed = true;
        self.m_resumeHandleOpen = true;
        return true;
    }

    static bool UpdateBegin(void* context, const uint32_t expectedSize) {
        auto& self = Self(context);
        self.m_resumed = false;
        self.m_resumeHandleOpen = false;
        return ::Update.begin(expectedSize);
    }

    static size_t UpdateWrite(void* context,
                              const uint8_t* const data,
                              const size_t len) {
        auto& self = Self(context);
        if (self.m_resumed) {
            return self.m_resumeHandleOpen &&
                   esp_ota_write(self.m_resumeHandle, data, len) == ESP_OK ? len : 0U;
        }
        return ::Update.write(const_cast<uint8_t*>(data), len);
    }

    static bool TargetCanBeActivated(
        void* context,
        const modules::OtaPostBootSlotIdentity& target,
        const modules::OtaImageIdentity& identity) {
        auto& self = Self(context);
        modules::OtaPostBootSnapshot fresh;
        return self.m_sourceVerified && target.address == self.m_target.address &&
               target.subtype == self.m_target.subtype &&
               identity.bootPolicy.status == modules::OtaBootPolicyStatus::Known &&
               identity.bootPolicy.epoch == modules::OTA_BOOT_POLICY_SDK_EPOCH &&
               self.ReadObservedSnapshot(fresh) &&
               modules::OtaPostBootSnapshotsMatch(self.m_source, fresh);
    }

    static bool UpdateEnd(void* context) {
        auto& self = Self(context);
        // Any failed activation/readback leaves current SDK state unknown.
        self.m_publishSnapshot = true;
        self.m_snapshotAvailable = false;
        self.m_observedStamp = ota_evidence_internal::CaptureStamp();
        if (self.m_resumed) {
            const esp_partition_t* target = nullptr;
            if (!self.m_resumeHandleOpen || !IsCurrentTarget(self, self.m_target, target) ||
                esp_partition_write(target, 0U, self.m_resumeHeader.data(),
                                    self.m_resumeHeader.size()) != ESP_OK) return false;
            const auto result = esp_ota_end(self.m_resumeHandle);
            self.m_resumeHandleOpen = false;
            if (result != ESP_OK || esp_ota_set_boot_partition(target) != ESP_OK) return false;
        } else if (!::Update.end(false) || ::Update.hasError()) return false;
        modules::OtaPostBootSnapshot selected;
        if (!self.ReadObservedSnapshot(selected) ||
            selected.selected.address != self.m_target.address ||
            selected.selected.subtype != self.m_target.subtype ||
            selected.running.address != self.m_source.running.address ||
            selected.selectedSequence != self.m_expectedSequence ||
            selected.selectedEntry == self.m_source.selectedEntry ||
            selected.selectors[self.m_source.selectedEntry] !=
                self.m_source.selectors[self.m_source.selectedEntry]) {
            return false;
        }
        const auto& entry = selected.selectors[selected.selectedEntry];
        // SDK activation publishes NEW. Its raw record is the attempt identity;
        // the preceding VALID selector remains untouched as rollback.
        return entry[24U] == 0U && entry[25U] == 0U &&
               entry[26U] == 0U && entry[27U] == 0U;
    }

    static void UpdateAbort(void* context) {
        auto& self = Self(context);
        if (self.m_resumed) {
            if (self.m_resumeHandleOpen) (void)esp_ota_abort(self.m_resumeHandle);
        } else {
            ::Update.abort();
        }
        self.m_resumeHandleOpen = false;
        self.m_resumed = false;
        self.m_sourceVerified = false;
    }

    hardware::RmtFlashArbiter& m_arbiter;
    modules::OtaPlatformTransaction m_transaction;
    modules::OtaPostBootSnapshot m_source{};
    modules::OtaPostBootSlotIdentity m_target{};
    modules::OtaPostBootSnapshot m_observedSnapshot{};
    modules::OtaAdmissionEvidence m_admission{};
    ota_evidence_internal::SnapshotStamp m_observedStamp{};
    uint32_t m_expectedSequence = 0U;
    esp_ota_handle_t m_resumeHandle = 0U;
    std::array<uint8_t, modules::OTA_RESUME_HEADER_BYTES> m_resumeHeader{};
    TickType_t m_resumeStarted = 0U;
    bool m_resumeInProgress = false;
    bool m_resumed = false;
    bool m_resumeHandleOpen = false;
    bool m_sourceVerified = false;
    bool m_publishSnapshot = false;
    bool m_snapshotAvailable = false;
};

#endif

} // namespace

modules::OtaPlatformAdapter* InitializeEsp32OtaPlatformAdapter(
    hardware::RmtFlashArbiter& flashArbiter) {
#if defined(ARDUINO) && defined(LITCH_ESP32S3)
    if (!InitializeEsp32OtaPostBootWorker(flashArbiter)) {
        return nullptr;
    }
    // Program-lifetime SDK adapter: BLE retains this non-owning pointer.
    static Esp32S3OtaPlatformAdapter adapter(flashArbiter);
    return &adapter.Adapter();
#else
    (void)flashArbiter;
    return nullptr;
#endif
}

} // namespace firmware
