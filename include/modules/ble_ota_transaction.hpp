#pragma once

#include <cstddef>
#include <cstdint>
#include "fxc/ota_transaction.hpp"
#include "modules/ota_resume.hpp"

namespace modules {

#if defined(LITCH_ESP32S3) || defined(LITCH_NATIVE)
inline constexpr uint32_t BLE_OTA_SLOT_BYTES = 0x330000U;
#else
inline constexpr uint32_t BLE_OTA_SLOT_BYTES = 0x140000U;
#endif
inline constexpr size_t BLE_OTA_MAX_CHUNK_BYTES = 512U;
inline constexpr uint32_t BLE_OTA_INACTIVITY_TIMEOUT_MS = 30000U;
inline constexpr uint8_t BLE_OTA_MAX_BURST_COUNT = 48U;

enum class BleOtaRejectedBeginReason : uint8_t {
    None = 0,
    OversizedControl,
    EventQueueFull,
};

struct BleOtaRejectedBeginSignal {
    uint32_t cleanupEpoch = 0U;
    BleOtaRejectedBeginReason reason = BleOtaRejectedBeginReason::None;
};

enum class BleOtaBeginCandidateResolution : uint8_t {
    Unrelated = 0,
    Accepted,
    RejectAndInvalidate,
};

struct BleOtaControlIngressClassification {
    bool beginCandidate = false;
    bool acceptForQueue = false;
    BleOtaRejectedBeginReason rejectReason =
        BleOtaRejectedBeginReason::None;
};

bool IsBleOtaBeginControlCandidate(const char* data, size_t len);
BleOtaControlIngressClassification ClassifyBleOtaControlIngress(
    const char* data,
    size_t len,
    size_t maxControlBytes);
BleOtaBeginCandidateResolution ResolveBleOtaBeginCandidate(
    bool callbackClassifiedBegin,
    bool parsedBegin,
    bool beginAccepted);
BleOtaRejectedBeginSignal ResolveBleOtaBeginIngressRejectSignal(
    bool callbackClassifiedBegin,
    bool enqueued,
    uint32_t sessionEpoch,
    BleOtaRejectedBeginReason rejectionReason);
const char* BleOtaRejectedBeginErrorDetail(
    BleOtaRejectedBeginReason reason);
uint8_t ClampBleOtaBurstCount(uint32_t requestedBurstCount);
uint32_t ClampBleOtaWindowBytes(uint32_t requestedWindowBytes,
                                uint16_t negotiatedChunkBytes);
size_t FormatBleOtaErrorPayload(const char* detail,
                                size_t maxPayloadBytes,
                                char* out,
                                size_t outCapacity);

// Keep the product's slot layout, chunk budget, timeout and prefix proof
// here. The same receiver runs in the host harness and on the board.
using BleOtaTransactionResult = fxc::OtaTransactionResult;
using BleOtaBeginRequest = fxc::OtaBeginRequest<OtaResumeOffer>;
using BleOtaEndRequest = fxc::OtaEndRequest;
using BleOtaTransactionOps = fxc::OtaTransactionOps<OtaResumeOffer>;
using BleOtaTransaction = fxc::OtaTransaction<
    OtaResumeOffer, BLE_OTA_SLOT_BYTES, BLE_OTA_MAX_CHUNK_BYTES,
    BLE_OTA_INACTIVITY_TIMEOUT_MS>;

} // namespace modules
