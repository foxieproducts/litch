#include "modules/ble_ota_transaction.hpp"

#include "modules/ble_ota_chunk_queue.hpp"

#include <cstdio>
#include <string_view>

namespace modules {
namespace {

constexpr size_t kErrorJsonOverheadBytes = 8U;
constexpr char kFallbackCompactError[] = "error";

struct BleOtaCompactErrorAlias {
    std::string_view canonical;
    std::string_view compact;
};

constexpr BleOtaCompactErrorAlias kCompactErrorAliases[] = {
    {"invalid_begin", "inv_begin"},
    {"invalid_test_args", "test_args"},
    {"notify_test_failed", "notify_fail"},
    {"reboot_pending", "reboot_wait"},
    {"image_too_large", "image_large"},
    {"not_in_progress", "idle_ota"},
    {"size_overshoot", "overshoot"},
    {"size_mismatch", "wrong_size"},
    {"checksum_mismatch", "crc_mismatch"},
    {"invalid_chunk", "bad_chunk"},
    {"chunk_too_large", "large_chunk"},
};

static_assert(sizeof("inv_begin") - 1U <= 12U);
static_assert(sizeof("test_args") - 1U <= 12U);
static_assert(sizeof("notify_fail") - 1U <= 12U);
static_assert(sizeof("reboot_wait") - 1U <= 12U);
static_assert(sizeof("image_large") - 1U <= 12U);
static_assert(sizeof("idle_ota") - 1U <= 12U);
static_assert(sizeof("overshoot") - 1U <= 12U);
static_assert(sizeof("wrong_size") - 1U <= 12U);
static_assert(sizeof("crc_mismatch") - 1U <= 12U);
static_assert(sizeof("bad_chunk") - 1U <= 12U);
static_assert(sizeof("large_chunk") - 1U <= 12U);

std::string_view CompactBleOtaErrorAlias(
    const std::string_view canonical) {
    for (const BleOtaCompactErrorAlias& alias : kCompactErrorAliases) {
        if (alias.canonical == canonical) {
            return alias.compact;
        }
    }

    return std::string_view(kFallbackCompactError,
                            sizeof(kFallbackCompactError) - 1U);
}

} // namespace

bool IsBleOtaBeginControlCandidate(const char* const data,
                                   const size_t len) {
    if (data == nullptr || len == 0U) {
        return false;
    }

    const std::string_view packet(data, len);
    const size_t commandKey = packet.find("\"cmd\"");
    if (commandKey == std::string_view::npos) {
        return false;
    }
    size_t cursor = commandKey + 5U;
    while (cursor < packet.size() &&
           (packet[cursor] == ' ' || packet[cursor] == '\t' ||
            packet[cursor] == '\r' || packet[cursor] == '\n')) {
        ++cursor;
    }
    if (cursor >= packet.size() || packet[cursor] != ':') {
        return false;
    }
    ++cursor;
    while (cursor < packet.size() &&
           (packet[cursor] == ' ' || packet[cursor] == '\t' ||
            packet[cursor] == '\r' || packet[cursor] == '\n')) {
        ++cursor;
    }

    const std::string_view value = packet.substr(cursor);
    return value.compare(0U, 11U, "\"ota_begin\"") == 0 ||
           value.compare(0U, 15U, "\"ota_sim_begin\"") == 0;
}

BleOtaControlIngressClassification ClassifyBleOtaControlIngress(
    const char* const data,
    const size_t len,
    const size_t maxControlBytes) {
    const bool beginCandidate =
        IsBleOtaBeginControlCandidate(data, len);
    return BleOtaControlIngressClassification{
        beginCandidate,
        len <= maxControlBytes,
        (len <= maxControlBytes)
            ? BleOtaRejectedBeginReason::None
            : BleOtaRejectedBeginReason::OversizedControl,
    };
}

BleOtaBeginCandidateResolution ResolveBleOtaBeginCandidate(
    const bool callbackClassifiedBegin,
    const bool parsedBegin,
    const bool beginAccepted) {
    if (!callbackClassifiedBegin && !parsedBegin) {
        return BleOtaBeginCandidateResolution::Unrelated;
    }
    if (callbackClassifiedBegin && parsedBegin && beginAccepted) {
        return BleOtaBeginCandidateResolution::Accepted;
    }
    return BleOtaBeginCandidateResolution::RejectAndInvalidate;
}

BleOtaRejectedBeginSignal ResolveBleOtaBeginIngressRejectSignal(
    const bool callbackClassifiedBegin,
    const bool enqueued,
    const uint32_t sessionEpoch,
    const BleOtaRejectedBeginReason rejectionReason) {
    if (!callbackClassifiedBegin || enqueued || sessionEpoch == 0U) {
        return BleOtaRejectedBeginSignal{};
    }

    return BleOtaRejectedBeginSignal{
        sessionEpoch,
        rejectionReason,
    };
}

const char* BleOtaRejectedBeginErrorDetail(
    const BleOtaRejectedBeginReason reason) {
    switch (reason) {
        case BleOtaRejectedBeginReason::OversizedControl:
            return "invalid_begin";
        case BleOtaRejectedBeginReason::EventQueueFull:
            return "queue_full";
        case BleOtaRejectedBeginReason::None:
            break;
    }

    return "invalid_begin";
}

uint8_t ClampBleOtaBurstCount(const uint32_t requestedBurstCount) {
    if (requestedBurstCount == 0U) {
        return 1U;
    }
    if (requestedBurstCount > BLE_OTA_MAX_BURST_COUNT) {
        return BLE_OTA_MAX_BURST_COUNT;
    }
    return static_cast<uint8_t>(requestedBurstCount);
}

uint32_t ClampBleOtaWindowBytes(const uint32_t requestedWindowBytes,
                                const uint16_t negotiatedChunkBytes) {
    if (negotiatedChunkBytes == 0U ||
        negotiatedChunkBytes > BLE_OTA_MAX_CHUNK_BYTES) {
        return 0U;
    }
    const uint32_t burstCapacityBytes =
        static_cast<uint32_t>(negotiatedChunkBytes) *
        static_cast<uint32_t>(BLE_OTA_MAX_BURST_COUNT);
    const uint32_t capacityBytes =
        (burstCapacityBytes < BleOtaChunkQueue::GUARANTEED_PAYLOAD_BYTES)
            ? burstCapacityBytes
            : static_cast<uint32_t>(
                  BleOtaChunkQueue::GUARANTEED_PAYLOAD_BYTES);
    const uint32_t minimumWindowBytes =
        (capacityBytes < 1024U) ? capacityBytes : 1024U;
    if (requestedWindowBytes < minimumWindowBytes) {
        return minimumWindowBytes;
    }
    return (requestedWindowBytes > capacityBytes)
               ? capacityBytes
               : requestedWindowBytes;
}

size_t FormatBleOtaErrorPayload(const char* const detail,
                                const size_t maxPayloadBytes,
                                char* const out,
                                const size_t outCapacity) {
    if (out == nullptr || outCapacity == 0U || maxPayloadBytes == 0U) {
        return 0U;
    }

    const std::string_view canonical =
        (detail != nullptr) ? std::string_view(detail) : std::string_view();
    std::string_view encoded = canonical;
    const size_t maxTokenBytes =
        (maxPayloadBytes > kErrorJsonOverheadBytes)
            ? (maxPayloadBytes - kErrorJsonOverheadBytes)
            : 0U;
    if (encoded.size() > maxTokenBytes) {
        encoded = CompactBleOtaErrorAlias(canonical);
    }
    if (encoded.size() > maxTokenBytes) {
        encoded = std::string_view(kFallbackCompactError,
                                   sizeof(kFallbackCompactError) - 1U);
    }

    const int written = std::snprintf(out,
                                      outCapacity,
                                      "{\"e\":\"%.*s\"}",
                                      static_cast<int>(encoded.size()),
                                      encoded.data());
    if (written <= 0 ||
        static_cast<size_t>(written) >= outCapacity) {
        out[0] = '\0';
        return 0U;
    }

    const size_t payloadLen = static_cast<size_t>(written);
    if (payloadLen > maxPayloadBytes) {
        out[0] = '\0';
        return 0U;
    }
    return payloadLen;
}

} // namespace modules
