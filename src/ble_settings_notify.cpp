#include "modules/ble_settings.hpp"

#if defined(LITCH_BLE)

#include <ArduinoJson.h>

#include <cstddef>
#include <cstring>

#include <NimBLEDevice.h>

#include "logger.hpp"
#include "modules/ble_settings_async.hpp"
#include "modules/settings_registry.hpp"
#include "modules/ble_settings_value_codec.hpp"
#include "modules/control_mutation_service.hpp"

namespace modules {

namespace {

constexpr size_t SETTINGS_NOTIFY_JSON_CAPACITY = 128;
constexpr size_t SETTINGS_NOTIFY_BUFFER_CAPACITY = 128;

bool EncodeJson(const JsonDocument& doc, char* outBuffer, const size_t outCapacity, size_t& outLen) {
    outLen = serializeJson(doc, outBuffer, outCapacity);
    return outLen > 0U && outLen < outCapacity;
}

} // namespace

bool BleSettings::NotifySettingChanged(const SettingsStore& settings,
                                      const fxe::SettingDescriptor& descriptor,
                                      const uint16_t settingIndex) {
    const uint32_t connectionEpoch = CurrentConnectionEpoch();
    if (m_readWriteCharacteristic == nullptr ||
        !OwnsConnectionEpoch(connectionEpoch)) {
        return false;
    }

    const size_t maxAsyncPayloadLen = ble_settings_async::GetNotificationPayloadLimit(m_responseConnectionHandle.load(std::memory_order_acquire));
    StaticJsonDocument<SETTINGS_NOTIFY_JSON_CAPACITY> doc;
    JsonArray compact = doc.to<JsonArray>();
    compact.add(settingIndex);
    switch (descriptor.type) {
        case fxe::SettingType::UInt32:
            compact.add(modules::settings_registry::ReadCurrentUInt32(
                settings, descriptor));
            break;
        case fxe::SettingType::Bool: {
            const bool defaultBool = descriptor.defaultUint != 0U;
            compact.add(settings.ReadValue(descriptor.key, defaultBool));
            break;
        }
        case fxe::SettingType::String:
        case fxe::SettingType::Enum: {
            const char* defaultStr = (descriptor.defaultStr != nullptr) ? descriptor.defaultStr : "";
            const char* value = settings.ReadValue(descriptor.key, defaultStr);
            compact.add((value != nullptr) ? value : "");
            break;
        }
    }

    char payload[SETTINGS_NOTIFY_BUFFER_CAPACITY] = {};
    size_t payloadLen = 0;
    if (!EncodeJson(doc, payload, sizeof(payload), payloadLen)) {
        logger::Warn("ble: notify payload too large for key=%s", descriptor.key);
        return false;
    }

    if (payloadLen > maxAsyncPayloadLen) {
        logger::Trace("ble: settings notify refresh fallback key=%s payload_len=%lu max_async_len=%lu",
                      descriptor.key,
                      static_cast<unsigned long>(payloadLen),
                      static_cast<unsigned long>(maxAsyncPayloadLen));
        doc.clear();
        JsonObject refreshOnly = doc.to<JsonObject>();
        refreshOnly["i"] = settingIndex;
        refreshOnly["r"] = 1;
        if (!EncodeJson(doc, payload, sizeof(payload), payloadLen) || payloadLen > maxAsyncPayloadLen) {
            logger::Warn("ble: notify refresh payload too large for key=%s", descriptor.key);
            return false;
        }
    }

    const uint16_t subscriptionValue =
        m_subscriptionValue.load(std::memory_order_acquire);
    if ((subscriptionValue & 0x03U) == 0U) {
        return false;
    }

    if (!m_productAccess.load(std::memory_order_acquire)) return false;
    const bool accepted = SendAdmittedResponse(
        subscriptionValue, payload, payloadLen,
        true);
    return accepted && OwnsConnectionEpoch(connectionEpoch);
}

bool BleSettings::UpdateChangeNotifications(const SettingsStore& settings, const bool connected) {
    if (!m_productAccess.load(std::memory_order_acquire)) return false;
    const uint32_t connectionEpoch = CurrentConnectionEpoch();
    if (!OwnsConnectionEpoch(connectionEpoch)) {
        return false;
    }
    const bool notifyEnabled =
        (m_subscriptionValue.load(std::memory_order_acquire) & 0x03U) != 0U;
    const uint32_t revision = settings.GetRevision();

    if (connected && notifyEnabled && m_readWriteCharacteristic != nullptr &&
        m_controlMutationService != nullptr) {
        for (size_t index = 0U; index < m_trackedControlRequestCount;) {
            ControlMutationOutcome completion;
            if (!m_controlMutationService->TryPeekCompletion(
                    m_trackedControlRequestIds[index], completion)) {
                ++index;
                continue;
            }
            if (!SendControlOutcome(completion)) {
                return false;
            }
            (void)m_controlMutationService->AcceptCompletion(
                completion.requestId);
            RemoveTrackedControlRequestAt(index);
        }
    }

    if (!connected || (revision == m_lastNotifiedRevision &&
        (!notifyEnabled || m_pendingChangedIndices == 0U))) {
        return false;
    }

    const auto pass = notifyEnabled ? SnapshotPass::Notify : SnapshotPass::Observe;
    const bool changed = ScanSnapshot(settings, pass);
    m_lastNotifiedRevision = revision;
    return changed;
}

bool BleSettings::ScanSnapshot(const SettingsStore& settings, const SnapshotPass pass) {
    namespace schema = settings_registry::schema;
    bool changed = false;
    size_t count = 0U;
    const auto* descriptors = settings_registry::EnumerateAll(count);
    size_t number = 0U;
    size_t text = 0U;
    schema::VisitSnapshot(descriptors, count, [&](const auto& descriptor, size_t index) {
        const uint64_t bit = uint64_t{1} << index;
        bool different = (m_snapshotUsed & bit) == 0U;
        if (schema::UsesTextCell(descriptor.type)) {
            auto& previous = m_snapshotText[text++];
            SnapshotText current{};
            if (!ble_settings_value_codec::SerializeCurrentValueForSnapshot(
                    settings, descriptor, current.data(), current.size())) {
                // Initial capture of an overlength value historically remembers
                // an empty cell. A later unreadable value defers any pending send.
                if (pass == SnapshotPass::Initialize) {
                    previous[0] = '\0';
                    m_snapshotUsed |= bit;
                }
                return;
            }
            different = different || std::strcmp(previous.data(), current.data()) != 0;
            if (different) previous = current;
        } else {
            auto& previous = m_snapshotNumbers[number++];
            const uint32_t value = descriptor.type == fxe::SettingType::Bool
                ? settings.ReadValue(descriptor.key, descriptor.defaultUint != 0U)
                : settings_registry::ReadCurrentUInt32(settings, descriptor);
            different = different || previous != value;
            previous = value;
        }
        m_snapshotUsed |= bit;
        if (pass == SnapshotPass::Initialize) return;
        if (different) {
            changed = true;
            m_pendingChangedIndices |= bit;
        }
        if (pass == SnapshotPass::Notify && (m_pendingChangedIndices & bit) != 0U &&
            NotifySettingChanged(settings, descriptor, static_cast<uint16_t>(index))) {
            m_pendingChangedIndices &= ~bit;
        }
    });
    return changed;
}

} // namespace modules

#endif
