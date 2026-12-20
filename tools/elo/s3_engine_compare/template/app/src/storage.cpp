#include <atomic>
#include <esp_err.h>
#include <esp_flash.h>
#include <esp_partition.h>
// These SDK writes are unreachable on the audited app path. Refuse and count
// any attempted write so that the handoff acknowledgment can attest to it.
std::atomic<uint32_t> blockedStorage{0};
static esp_err_t Refuse() {
    ++blockedStorage;
    return ESP_ERR_INVALID_STATE;
}
extern "C" esp_err_t __wrap_nvs_flash_init() { return Refuse(); }
extern "C" esp_err_t __wrap_nvs_flash_erase() { return Refuse(); }
extern "C" esp_err_t __wrap_esp_partition_write(const esp_partition_t*, size_t, const void*, size_t) { return Refuse(); }
extern "C" esp_err_t __wrap_esp_partition_erase_range(const esp_partition_t*, size_t, size_t) { return Refuse(); }
extern "C" esp_err_t __wrap_esp_flash_write(esp_flash_t*, const void*, uint32_t, uint32_t) { return Refuse(); }
extern "C" esp_err_t __wrap_esp_flash_erase_region(esp_flash_t*, uint32_t, uint32_t) { return Refuse(); }
