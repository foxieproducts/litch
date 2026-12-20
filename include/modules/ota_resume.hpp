#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace modules {
class OtaImageIdentityCollector;

inline constexpr uint32_t OTA_RESUME_ALIGNMENT = 4096U;
inline constexpr size_t OTA_RESUME_HEADER_BYTES = 16U;
inline constexpr size_t OTA_RESUME_HEX_BYTES = 104U;

struct OtaResumeOffer {
    uint32_t offset = 0U;
    std::array<uint8_t, OTA_RESUME_HEADER_BYTES> header{};
    std::array<uint8_t, 32U> prefixSha256{};
    [[nodiscard]] bool ValidFor(uint32_t size) const {
        return offset != 0U && offset < size &&
               offset % OTA_RESUME_ALIGNMENT == 0U && header[0] == 0xE9U;
    }
};

// Exactly 8 offset, 32 original header and 64 SHA-256 lowercase hex digits.
bool ParseOtaResumeOffer(std::string_view hex, OtaResumeOffer& out);

struct OtaResumeReader {
    void* context = nullptr;
    // raw=true checks physical erased bytes even when flash encryption is on.
    bool (*read)(void*, uint32_t offset, uint8_t* out, size_t len, bool raw) = nullptr;
};

// Reconstructs the original image prefix using the withheld header and actual
// flash. Leaves the collector and CRC usable only on success. Reads are bounded.
bool RebuildOtaResumePrefix(const OtaResumeOffer& offer, uint32_t size,
                            OtaResumeReader reader,
                            OtaImageIdentityCollector& identity,
                            uint32_t& crcState,
                            uint8_t* scratch = nullptr,
                            size_t scratchBytes = 0U);
// Full begin response. Compact progress already owns the key "r".
bool FormatOtaBeginStatus(char* out, size_t capacity, bool simulation,
                          uint32_t received, uint32_t total, uint16_t chunk,
                          uint8_t burst, uint32_t window, bool resumed);
} // namespace modules
