#include "modules/ota_resume.hpp"
#include "modules/ota_image_identity.hpp"
#include "foxie_embedded/checksum.hpp"

#include <algorithm>
#include <cstring>
#include <cstdio>

namespace modules {
namespace {
int Nibble(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}
bool Decode(std::string_view text, uint8_t* bytes, size_t size) {
    if (text.size() != size * 2U) return false;
    for (size_t i = 0; i < size; ++i) {
        const int hi = Nibble(text[2U * i]), lo = Nibble(text[2U * i + 1U]);
        if (hi < 0 || lo < 0) return false;
        bytes[i] = static_cast<uint8_t>((hi << 4) | lo);
    }
    return true;
}
}
bool ParseOtaResumeOffer(std::string_view hex, OtaResumeOffer& out) {
    out = {};
    if (hex.size() != OTA_RESUME_HEX_BYTES) return false;
    OtaResumeOffer parsed;
    uint8_t offset[4]{};
    if (!Decode(hex.substr(0, 8), offset, sizeof(offset)) ||
        !Decode(hex.substr(8, 32), parsed.header.data(), parsed.header.size()) ||
        !Decode(hex.substr(40, 64), parsed.prefixSha256.data(), parsed.prefixSha256.size())) return false;
    for (uint8_t b : offset) parsed.offset = (parsed.offset << 8U) | b;
    if (parsed.offset == 0U || parsed.offset % OTA_RESUME_ALIGNMENT != 0U ||
        parsed.header[0] != 0xE9U) return false;
    out = parsed;
    return true;
}
bool RebuildOtaResumePrefix(const OtaResumeOffer& offer, uint32_t size,
                            OtaResumeReader reader, OtaImageIdentityCollector& identity,
                            uint32_t& crcState, uint8_t* scratch,
                            const size_t scratchBytes) {
    crcState = 0U;
    if (!offer.ValidFor(size) || !reader.read) return false;
    uint8_t fallbackBlock[512];
    const bool useScratch = scratch != nullptr && scratchBytes >= 512U;
    uint8_t* const block = useScratch ? scratch : fallbackBlock;
    const size_t blockBytes = useScratch
                                  ? std::min(scratchBytes,
                                             static_cast<size_t>(OTA_RESUME_ALIGNMENT))
                                  : sizeof(fallbackBlock);
    if (!reader.read(reader.context, 0U, block, OTA_RESUME_HEADER_BYTES, true)) return false;
    for (size_t i = 0; i < OTA_RESUME_HEADER_BYTES; ++i) if (block[i] != 0xFFU) return false;
    Sha256 sha;
    uint32_t crc = 0xFFFFFFFFU;
    for (uint32_t offset = 0U; offset < offer.offset;) {
        const size_t len = std::min<size_t>(blockBytes, offer.offset - offset);
        size_t skip = 0;
        if (offset == 0U) {
            skip = OTA_RESUME_HEADER_BYTES;
            std::memcpy(block, offer.header.data(), skip);
        }
        if (!reader.read(reader.context, offset + skip, block + skip, len - skip, false) ||
            !sha.Update(block, len) || !identity.Append(block, len)) return false;
        crc = fxe::UpdateCrc32(crc, block, len);
        offset += static_cast<uint32_t>(len);
    }
    const auto digest = sha.Finish();
    // SDK SHA failure returns an all-zero digest.
    if (std::all_of(digest.begin(), digest.end(), [](uint8_t b) { return b == 0U; }) ||
        digest != offer.prefixSha256) return false;
    crcState = crc;
    return true;
}
bool FormatOtaBeginStatus(char* out, size_t capacity, bool simulation,
                          uint32_t received, uint32_t total, uint16_t chunk,
                          uint8_t burst, uint32_t window, bool resumed) {
    if (!out || capacity == 0U) return false;
    const int n = std::snprintf(out, capacity,
        "{\"st\":\"begin\",\"proto\":2,\"sim\":%u,\"rx\":%lu,\"total\":%lu,\"chunk\":%u,\"burst\":%u,\"window\":%lu%s}",
        simulation ? 1U : 0U, static_cast<unsigned long>(received),
        static_cast<unsigned long>(total), static_cast<unsigned>(chunk),
        static_cast<unsigned>(burst), static_cast<unsigned long>(window),
        resumed ? ",\"resumed\":1" : "");
    return n > 0 && static_cast<size_t>(n) < capacity;
}
} // namespace modules
