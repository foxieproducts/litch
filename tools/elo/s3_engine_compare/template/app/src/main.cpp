#include "bench.hpp"
#include <Arduino.h>
#include <USB.h>
#include <esp32-hal-tinyusb.h>
#include <esp_heap_caps.h>
#include <esp_mac.h>
#include <esp_ota_ops.h>
#include <esp_system.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>
#include <atomic>
#include <cerrno>
#include <cstdlib>
#include <cstring>

extern std::atomic<uint32_t> blockedStorage;
namespace {
using namespace bench;
enum class Action { Run, Isolated, Suite, EnablePie };
struct Command {
    Action action = Action::Run;
    Job job{};
    unsigned rounds = 1, nodes = 8192, ms = 1000, depth = 4;
    bool pie = false;
};
constexpr const char* PREFIX = "litch-rust-cpp-s3-v1";
const char* const OPT =
#ifdef BENCH_FULL_CPP_O3
    "engine-o3";
#else
    "product-opt";
#endif
char serialId[13]{}, elf[65]{};
uint32_t nonce;
std::atomic<bool> busy{false};
std::atomic<bool> pieStatus{false};
TaskHandle_t worker = nullptr;
QueueHandle_t queue;
constexpr unsigned RAM = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
bool Number(const char* token, unsigned low, unsigned high, unsigned& out) {
    if (token == nullptr || *token < '0' || *token > '9') return false;
    errno = 0;
    char* end = nullptr;
    const unsigned long value = std::strtoul(token, &end, 10);
    if (errno || *end != '\0' || value < low || value > high) return false;
    out = value;
    return true;
}
void Status() {
    Serial.printf("BENCH status app=%s serial=%s nonce=%08x elf=%s usb=303a:4001 mhz=%u worker_core=%u worker_stack=%u worker=%u busy=%u phase=%s opt=%s cpp_workspace=%u rust_tables=%u rust_tt_entry=%u heap=%u largest=%u min_heap=%u storage_attempts=%u\n",
        PREFIX,serialId,nonce,elf,unsigned(getCpuFrequencyMhz()),WORKER_CORE,WORKER_STACK,unsigned(worker!=nullptr),
        unsigned(busy.load()),pieStatus.load() ? "pie" : "scalar",OPT,CppWorkspaceBytes(),
        bench_rust_tables_bytes(),bench_rust_tt_entry_bytes(),unsigned(heap_caps_get_free_size(RAM)),
        unsigned(heap_caps_get_largest_free_block(RAM)),unsigned(heap_caps_get_minimum_free_size(RAM)),
        unsigned(blockedStorage.load()));
}
bool Single(const Job& job) {
    const bool ok = Run(job);
    if (!ok) Serial.printf("BENCH failure nonce=%08x arm=%s case=%u work=%s limit=%u tt=%u\n",
                          nonce,Name(job.arm),job.caseId,Name(job.work),job.limit,job.tt);
    return ok;
}
bool Suite(const Command& cmd) {
    if (cmd.pie != RustPieEnabled()) return false;
    const Arm rust = cmd.pie ? Arm::RustPie : Arm::RustScalar;
    const Arm cpp = cmd.pie ? Arm::CppRawPie : Arm::CppRawScalar;
    const Arm product = cmd.pie ? Arm::CppProductPie : Arm::CppProductScalar;
    for (unsigned r = 0; r < cmd.rounds; ++r) {
        const Arm rows[] = {r % 2U ? rust : cpp, r % 2U ? cpp : rust};
        for (Arm arm : rows) if (!Single({arm, Work::Row, 1, 4096, TT_SLOTS})) return false;
        for (unsigned c = 1; c <= 6; ++c) {
            const Arm lanes[] = {(r+c) % 2U ? rust : cpp, (r+c) % 2U ? cpp : rust};
            for (Work kernel : {Work::Refresh,Work::Forward,Work::Update})
                for (Arm arm : lanes) if (!Single({arm,kernel,c,256,TT_SLOTS})) return false;
            for (Work search : {Work::Nodes,Work::Millis,Work::Depth}) {
                const uint32_t limit = search == Work::Nodes ? cmd.nodes : search == Work::Millis ? cmd.ms : cmd.depth;
                for (Arm arm : lanes) if (!Single({arm,search,c,limit,TT_SLOTS})) return false;
                if (!Single({product,search,c,limit,TT_SLOTS})) return false;
            }
        }
    }
    return true;
}
struct IsolatedContext { Job job; TaskHandle_t parent; bool ok; };
void IsolatedWorker(void* data) {
    auto* ctx = static_cast<IsolatedContext*>(data);
    ctx->ok = Single(ctx->job);
    xTaskNotifyGive(ctx->parent);
    vTaskDelete(nullptr);
}
void Worker(void*) {
    for (;;) {
        Command cmd;
        if (xQueueReceive(queue,&cmd,portMAX_DELAY) != pdTRUE) continue;
        bool ok = false;
        switch (cmd.action) {
            case Action::Run: ok = Single(cmd.job); break;
            case Action::Isolated: {
                IsolatedContext ctx{cmd.job, xTaskGetCurrentTaskHandle(), false};
                if (xTaskCreatePinnedToCore(IsolatedWorker,"fresh_bench",bench::WORKER_STACK,
                                            &ctx,2,nullptr,bench::WORKER_CORE) == pdPASS) {
                    ulTaskNotifyTake(pdTRUE,portMAX_DELAY);
                    ok = ctx.ok;
                }
                break;
            }
            case Action::Suite: ok = Suite(cmd); break;
            case Action::EnablePie:
                ok = EnableRustPie();
                pieStatus.store(RustPieEnabled());
                break;
        }
        busy.store(false);
        Serial.printf("BENCH done nonce=%08x ok=%u phase=%s storage_attempts=%u\n",nonce,unsigned(ok),
                      pieStatus.load() ? "pie" : "scalar",unsigned(blockedStorage.load()));
    }
}
void Queue(const Command& cmd) {
    if (!worker || !queue || busy.exchange(true)) { Serial.println("BENCH rejected busy-or-worker-unavailable"); return; }
    Serial.printf("BENCH accepted nonce=%08x\n",nonce);
    if (xQueueSend(queue,&cmd,0) != pdTRUE) { busy.store(false); Serial.println("BENCH rejected queue"); }
}
void Dispatch(char* line) {
    char* argv[9]{};
    unsigned argc = 0;
    char* save = nullptr;
    for (auto* s = strtok_r(line," \t",&save); s != nullptr; s = strtok_r(nullptr," \t",&save)) {
        if (argc == 9U) { Serial.println("BENCH rejected syntax"); return; }
        argv[argc++] = s;
    }
    if (argc < 2 || std::strcmp(argv[0],"bench") != 0) return;
    if (argc == 2 && !std::strcmp(argv[1],"status")) { Status(); return; }
    if ((argc == 2 || argc == 3) && !std::strcmp(argv[1],"reboot-rom")) {
        char expected[9];
        snprintf(expected,sizeof(expected),"%08x",nonce);
        if (busy.load() || (argc == 3 && std::strcmp(argv[2],expected))) {
            Serial.println("BENCH rejected busy-or-wrong-nonce"); return;
        }
        Serial.printf("BENCH reboot-rom ready app=%s serial=%s nonce=%08x no_storage_writes=1 storage_attempts=%u\n",
                      PREFIX,serialId,nonce,unsigned(blockedStorage.load()));
        Serial.flush();
        vTaskDelay(pdMS_TO_TICKS(150));
        usb_persist_restart(RESTART_BOOTLOADER);
        return;
    }
    if (std::strcmp(serialId,BENCH_DEVICE_SERIAL)) { Serial.println("BENCH rejected device-identity"); return; }
    Command cmd;
    if (argc == 2 && !std::strcmp(argv[1],"enable-pie")) { cmd.action = Action::EnablePie; Queue(cmd); return; }
    if (argc >= 3 && argc <= 7 && !std::strcmp(argv[1],"suite")) {
        cmd.action = Action::Suite;
        cmd.pie = !std::strcmp(argv[2],"pie");
        if ((!cmd.pie && std::strcmp(argv[2],"scalar")) ||
            (argc > 3 && !Number(argv[3],1,5,cmd.rounds)) || (argc > 4 && !Number(argv[4],64,2000000,cmd.nodes)) ||
            (argc > 5 && !Number(argv[5],25,60000,cmd.ms)) || (argc > 6 && !Number(argv[6],1,12,cmd.depth))) {
            Serial.println("BENCH rejected suite-args"); return;
        }
        Queue(cmd); return;
    }
    if ((argc == 6 || argc == 7) && (!std::strcmp(argv[1],"run") || !std::strcmp(argv[1],"isolated"))) {
        if (!std::strcmp(argv[1],"isolated")) cmd.action = Action::Isolated;
        unsigned arm = 0, work = 0;
        while (arm < 6U && std::strcmp(argv[2],Name(static_cast<Arm>(arm)))) ++arm;
        while (work < 8U && std::strcmp(argv[4],Name(static_cast<Work>(work)))) ++work;
        if (arm >= 6U || work >= 8U) { Serial.println("BENCH rejected arm-or-work"); return; }
        constexpr unsigned CAP[] = {4096,4096,4096,2000000,60000,12,100000,4096};
        if (!Number(argv[3],1,12,cmd.job.caseId) || !Number(argv[5],1,CAP[work],cmd.job.limit) ||
            (argc == 7 && (!Number(argv[6],320,1365,cmd.job.tt) ||
             (cmd.job.tt != 320 && cmd.job.tt != 426 && cmd.job.tt != 1365)))) {
            Serial.println("BENCH rejected case-limit-tt"); return;
        }
        cmd.job.arm = static_cast<Arm>(arm);
        cmd.job.work = static_cast<Work>(work);
        Queue(cmd); return;
    }
    Serial.println("BENCH rejected syntax");
}
void Console(void*) {
    char line[160]{};
    unsigned count = 0;
    bool overflow = false;
    for (;;) {
        int ch;
        while ((ch = Serial.read()) != -1) {
            if (ch == '\r' || ch == '\n') {
                if (count && !overflow) { line[count] = '\0'; Dispatch(line); }
                count = 0; overflow = false;
            } else if (count + 1U < sizeof(line)) line[count++] = static_cast<char>(ch);
            else overflow = true;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}
}
// This is the IDF startup symbol itself. The Arduino sketch entrypoint and
// its initArduino()/NVS/OTA lifecycle are absent from the app executable.
extern "C" void app_main() {
    uint8_t mac[6]{};
    if (esp_efuse_mac_get_default(mac) != ESP_OK) return;
    for (unsigned i = 0; i < 6; ++i) snprintf(serialId+2U*i,3,"%02x",unsigned(mac[i]));
    esp_ota_get_app_elf_sha256(elf,sizeof(elf));
    nonce = esp_random();
    setCpuFrequencyMhz(240);
    queue = xQueueCreate(1,sizeof(Command));
    if (queue) xTaskCreatePinnedToCore(Worker,"paired_engine",bench::WORKER_STACK,nullptr,2,&worker,bench::WORKER_CORE);
    USB.VID(0x303a); USB.PID(0x4001);
    USB.manufacturerName("Litch");
    USB.productName("Litch S3 engine benchmark");
    USB.serialNumber(serialId);
    Serial.enableReboot(false); // Only the explicit ROM handoff may reset the app.
    Serial.begin();
    if (!USB.begin()) return;
    xTaskCreatePinnedToCore(Console,"paired_usb",6144,nullptr,2,nullptr,1);
}
