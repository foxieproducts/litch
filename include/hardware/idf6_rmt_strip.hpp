#pragma once

#if defined(ARDUINO_ARCH_ESP32) && defined(LITCH_HW_VARIANT_S3)
#include <esp_idf_version.h>
#if ESP_IDF_VERSION_MAJOR >= 6
#define LITCH_S3_IDF6_RMT 1
#include <atomic>
#include <cstdint>
#include <driver/rmt_tx.h>
#include <freertos/FreeRTOS.h>

namespace hardware {

// A single physical GRB or GRBW output. The editing buffer stays writable
// while the RMT encoder consumes an immutable copy of the submitted frame.
class Idf6RmtStrip final {
  public:
    Idf6RmtStrip(uint16_t count, uint8_t pin, bool rgbOnly);
    ~Idf6RmtStrip();
    Idf6RmtStrip(const Idf6RmtStrip&) = delete;
    Idf6RmtStrip& operator=(const Idf6RmtStrip&) = delete;

    bool Begin();
    bool RestorePin();
    void ClearToBlack();
    void SetPixelColor(uint16_t index, uint8_t r, uint8_t g, uint8_t b, uint8_t w);
    bool IsDirty() const { return m_dirty.load(std::memory_order_acquire); }
    bool CanShow() const { return m_enabled && m_done.load(std::memory_order_acquire); }
    bool Submit(portMUX_TYPE& editingLock);

  private:
    void Release();
    static size_t Encode(const void* data, size_t size, size_t written, size_t free,
                         rmt_symbol_word_t* symbols, bool* done, void* context);
    static bool OnDone(rmt_channel_handle_t, const rmt_tx_done_event_data_t*, void* context);

    const uint16_t m_count;
    const uint8_t m_pin;
    const uint8_t m_channels;
    const uint16_t m_resetTicks;
    const size_t m_size;
    uint8_t* m_pixels = nullptr;
    rmt_channel_handle_t m_channel = nullptr;
    rmt_encoder_handle_t m_encoder = nullptr;
    bool m_enabled = false;
    std::atomic<uint32_t> m_dirty{1};
    std::atomic<uint32_t> m_done{1};
};

} // namespace hardware
#endif
#endif
