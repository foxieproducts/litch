#include "hardware/idf6_rmt_strip.hpp"

#ifdef LITCH_S3_IDF6_RMT
#include <cstring>
#include <esp_attr.h>
#include <esp_heap_caps.h>
#include <soc/soc_caps.h>

namespace hardware {

static_assert(std::atomic<uint32_t>::is_always_lock_free);

Idf6RmtStrip::Idf6RmtStrip(uint16_t count, uint8_t pin, bool rgbOnly)
    : m_count(count), m_pin(pin), m_channels(rgbOnly ? 3U : 4U),
      m_resetTicks(rgbOnly ? 6000U : 1600U), m_size(size_t(count) * m_channels) {}

Idf6RmtStrip::~Idf6RmtStrip() { Release(); }

void Idf6RmtStrip::Release() {
    if (m_enabled) ESP_ERROR_CHECK(rmt_disable(m_channel));
    if (m_channel) ESP_ERROR_CHECK(rmt_del_channel(m_channel));
    if (m_encoder) ESP_ERROR_CHECK(rmt_del_encoder(m_encoder));
    heap_caps_free(m_pixels);
    m_enabled = false;
    m_channel = nullptr;
    m_encoder = nullptr;
    m_pixels = nullptr;
}

bool Idf6RmtStrip::Begin() {
    if (m_enabled) return true;
    if (!m_size) return false;
    if (m_channel) return RestorePin();
    m_pixels = static_cast<uint8_t*>(heap_caps_calloc(
        2U, m_size, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    if (!m_pixels) return false;
    rmt_tx_channel_config_t channel{};
    channel.gpio_num = static_cast<gpio_num_t>(m_pin);
    channel.clk_src = RMT_CLK_SRC_DEFAULT;
    channel.resolution_hz = 20000000U;
    channel.mem_block_symbols = SOC_RMT_MEM_WORDS_PER_CHANNEL;
    channel.trans_queue_depth = 1;
    rmt_simple_encoder_config_t encoder{};
    encoder.callback = Encode;
    encoder.arg = this;
    encoder.min_chunk_size = 1;
    rmt_tx_event_callbacks_t events{};
    events.on_trans_done = OnDone;
    if (rmt_new_tx_channel(&channel, &m_channel) != ESP_OK ||
        rmt_new_simple_encoder(&encoder, &m_encoder) != ESP_OK ||
        rmt_tx_register_event_callbacks(m_channel, &events, this) != ESP_OK ||
        rmt_enable(m_channel) != ESP_OK) {
        Release();
        return false;
    }
    m_enabled = true;
    m_dirty.store(1, std::memory_order_release);
    return true;
}

bool Idf6RmtStrip::RestorePin() {
    if (!m_channel) return Begin();
    // The rail owner has drained both channels and held the data pins low.
    // IDF accepts a GPIO switch only while the channel is disabled.
    if (m_enabled) {
        if (!CanShow() || rmt_disable(m_channel) != ESP_OK) return false;
        m_enabled = false;
    }
    if (rmt_tx_switch_gpio(m_channel, static_cast<gpio_num_t>(m_pin), false) != ESP_OK ||
        rmt_enable(m_channel) != ESP_OK) return false;
    m_enabled = true;
    m_dirty.store(1, std::memory_order_release);
    return true;
}

void Idf6RmtStrip::ClearToBlack() {
    if (!m_pixels) return;
    std::memset(m_pixels, 0, m_size);
    m_dirty.store(1, std::memory_order_release);
}

void Idf6RmtStrip::SetPixelColor(uint16_t index, uint8_t r, uint8_t g, uint8_t b, uint8_t w) {
    if (index >= m_count || !m_pixels) return;
    auto* p = m_pixels + size_t(index) * m_channels;
    p[0] = g;
    p[1] = r;
    p[2] = b;
    if (m_channels == 4) p[3] = w;
    m_dirty.store(1, std::memory_order_release);
}

bool Idf6RmtStrip::Submit(portMUX_TYPE& editingLock) {
    if (!CanShow()) return false;
    auto* tx = m_pixels + m_size;
    portENTER_CRITICAL(&editingLock);
    const bool dirty = IsDirty();
    if (dirty) {
        std::memcpy(tx, m_pixels, m_size);
        m_dirty.store(0, std::memory_order_release);
    }
    portEXIT_CRITICAL(&editingLock);
    if (!dirty) return true;
    rmt_transmit_config_t transfer{};
    transfer.flags.queue_nonblocking = true;
    m_done.store(0, std::memory_order_release);
    if (rmt_transmit(m_channel, m_encoder, tx, m_size, &transfer) == ESP_OK) return true;
    m_done.store(1, std::memory_order_release);
    m_dirty.store(1, std::memory_order_release);
    return false;
}

size_t IRAM_ATTR Idf6RmtStrip::Encode(const void* data, size_t size, size_t written,
        size_t free, rmt_symbol_word_t* symbols, bool* done, void* context) {
    const auto* bytes = static_cast<const uint8_t*>(data);
    const auto* strip = static_cast<const Idf6RmtStrip*>(context);
    const size_t bits = size * 8U;
    size_t count = 0;
    while (count < free && written < bits) {
        const bool one = (bytes[written / 8U] & (0x80U >> (written % 8U))) != 0;
        ++written;
        // At 20 MHz these are 400/850 ns and 800/450 ns. Stretch the last
        // low phase to the same 300 us (GRB) or 80 us (GRBW) latch as before.
        rmt_symbol_word_t bit{};
        bit.duration0 = one ? 16U : 8U;
        bit.level0 = 1;
        bit.duration1 = written == bits ? strip->m_resetTicks : (one ? 9U : 17U);
        symbols[count++].val = bit.val;
    }
    *done = written == bits;
    return count;
}

bool IRAM_ATTR Idf6RmtStrip::OnDone(rmt_channel_handle_t, const rmt_tx_done_event_data_t*, void* context) {
    static_cast<Idf6RmtStrip*>(context)->m_done.store(1, std::memory_order_release);
    return false;
}

} // namespace hardware
#endif
