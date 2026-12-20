"""Check the native S3 image, installed partition table and retained policy hooks."""

import argparse
from dataclasses import asdict
import hashlib
import json
from pathlib import Path
import re
import shlex
import struct
import subprocess
import sys

from build import NVS_PAGE_PATCHED_SHA256, NVS_PAGE_SOURCE


ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))

from tools.release.firmware_artifact import (
    FirmwareBootPolicyStatus,
    inspect_firmware_bytes_with_policy,
)
from tools.dev.verify_usb_configuration import verify_ota_rollback_hook_source

# The release identity parser also handles numbered Beta versions.
sys.path.insert(0, str(ROOT / "tools/release"))
from release_identity import HEADER, firmware_version


# Stock 8 MB S3 partition table, 3,072 bytes starting at flash offset 0x8000.
SHIPPING_PARTITIONS_SHA256 = "1398ebb5dffdbd97386b8edbcfb30b4b505c0dbfc7d5c8f69588260c117947f9"

REQUIRED_SYMBOLS = (
    "litch_boot_policy_descriptor",
    "verifyRollbackLater",
    "__wrap_app_main",
    "__wrap_initArduino",
    "__wrap_esp_restart_noos",
    "__wrap_tinyusb_init",
    "__wrap_dcd_init",
    "__wrap_dcd_event_handler",
    "__wrap_dcd_edpt_xfer",
    "__wrap_dcd_int_enable",
    "__wrap_esp_intr_alloc",
    "__wrap_xQueueGenericSend",
    "__wrap_xQueueGenericSendFromISR",
    "__wrap_esp_partition_read",
    "__wrap_esp_partition_write",
    "__wrap_esp_partition_erase_range",
    "LitchSdkPairingAdmission",
    "LitchSdkReadPeerMetadata",
    "LitchSdkRollbackAddedPeers",
    "LitchSdkNvsBeginAccess",
    "LitchSdkNvsEndAccess",
    "btStarted",
    "tud_cdc_line_coding_cb",
    "tud_dfu_runtime_reboot_to_dfu_cb",
)


def check_startup_nvs(build, nm):
    compiled = json.loads((build / "compile_commands.json").read_text())
    targets = {
        "esp32-hal-misc.c": set(),
        "NimBLEDevice.cpp": {"LitchSdkNvsBeginAccess", "LitchSdkNvsEndAccess"},
    }
    for name, extra in targets.items():
        units = [build / row["output"]
                 for row in compiled if Path(row["file"]).name == name]
        if len(units) != 1:
            raise ValueError(f"Expected one NVS startup translation unit: {name}")
        symbols = {
            line.split()[-1] for line in subprocess.check_output(
                [nm, "--undefined-only", str(units[0])], text=True).splitlines() if line
        }
        if not {"nvs_flash_init", *extra} <= symbols or symbols & {
            "nvs_flash_erase", "nvs_flash_erase_partition", "esp_partition_erase_range",
        }:
            raise ValueError(f"Unexpected NVS startup calls in {name}")
    return list(targets)


def check_link_inputs(build):
    compiled = json.loads((build / "compile_commands.json").read_text())
    sources = (build / row["directory"] / row["file"] for row in compiled)
    pages = [source for source in sources if source.match(NVS_PAGE_SOURCE)]
    if len(pages) != 1:
        raise ValueError("Expected one source-built ESP-IDF NVS Page object")
    source = pages[0]
    if hashlib.sha256(source.read_bytes()).hexdigest() != NVS_PAGE_PATCHED_SHA256:
        raise ValueError("The target NVS Page compile input lacks the pinned recovery fix")
    map_text = (build / "litch_esp32s3.map").read_text()
    owner = "esp-idf/nvs_flash/libnvs_flash.a(nvs_page.cpp.obj)"
    if not re.search(r"^\s+\.text\._ZN3nvs4Page15mLoadEntryTableEv\s+"
                     r"0x[1-9a-f][0-9a-f]+\s+0x[1-9a-f][0-9a-f]*\s+"
                     + re.escape(owner) + r"$", map_text, re.MULTILINE):
        raise ValueError("The active NVS Page loader did not link from its SDK archive")
    rollback_owner = "esp-idf/main/libmain.a(ota_boot_health.cpp.obj)"
    if not re.search(r"^verifyRollbackLater\s+" + re.escape(rollback_owner) + r"$",
                     map_text, re.MULTILINE):
        raise ValueError("The app does not own the active delayed rollback hook")
    verify_ota_rollback_hook_source(ROOT / "src/ota_boot_health.cpp")
    return {"nvs_page_sha256": NVS_PAGE_PATCHED_SHA256, "nvs_page_owner": owner,
            "rollback_hook_owner": rollback_owner}


def image_at(binary, address, size):
    offset = 24
    for _ in range(binary[1]):
        start, length = struct.unpack_from("<II", binary, offset)
        offset += 8
        if start <= address and address + size <= start + length:
            begin = offset + address - start
            return binary[begin:begin + size]
        offset += length
    raise ValueError(f"Address 0x{address:x} is outside the image segments")


def check_ble_memory_reservation(binary, elf, nm, symbols):
    addresses = {}
    for line in symbols.splitlines():
        fields = line.split()
        if len(fields) in (3, 4) and re.fullmatch(r"[0-9a-fA-F]+", fields[0]):
            addresses.setdefault(fields[-1], []).append(
                (int(fields[0], 16), int(fields[1], 16) if len(fields) == 4 else 0))

    def symbol(name):
        matches = addresses.get(name, [])
        if len(matches) != 1:
            raise ValueError(f"Expected one linked BLE startup symbol {name}")
        return matches[0]

    def address(name):
        return symbol(name)[0]

    objdump = nm.removesuffix("nm") + "objdump"

    def instructions(name):
        start, size = symbol(name)
        dump = subprocess.check_output(
            [objdump, "-d", f"--start-address={start}", f"--stop-address={start + size}", str(elf)],
            text=True)
        return [(int(pc, 16), op.split(".")[0], arg) for pc, op, arg in re.findall(
            r"^[ \t]*([0-9a-f]+):[ \t]+[0-9a-f]+[ \t]+(\w+(?:\.\w+)?)[ \t]*([^\r\n]*)",
            dump, re.MULTILINE)]

    def references(arg, addr):
        return bool(re.search(rf"\b{addr:x}\s+<", arg))

    def call_at(code, name):
        target = address(name)
        for i, (_, op, arg) in enumerate(code):
            if not op.startswith("call"):
                continue
            if not op.startswith("callx") and references(arg, target):
                return i
            if op.startswith("callx") and i:
                _, previous, literal = code[i - 1]
                if previous == "l32r" and literal.split(",", 1)[0] == arg and references(literal, target):
                    return i
        raise ValueError(f"Startup disassembly does not call {name}")

    constructor = address("_setBleLibraryInUse")
    start, end = address("__init_array_start"), address("__init_array_end")
    if not (0 < end - start <= 4096 and (end - start) % 4 == 0):
        raise ValueError("Unexpected SDK constructor array bounds")
    entries = [target for (target,) in struct.iter_unpack("<I", image_at(binary, start, end - start))]
    if entries.count(constructor) != 1:
        raise ValueError("BLE memory constructor does not appear once in the flashed startup array")

    flag, flag_size = symbol("_bleLibraryInUse")
    writer = instructions("_setBleLibraryInUse")
    reader = instructions("bleInUse")

    def flag_ref(code):
        return next((arg.split(",", 1)[0] for _, op, arg in code
                     if op == "l32r" and references(arg, flag)), "")

    write_pointer, read_pointer = flag_ref(writer), flag_ref(reader)
    one = next((arg.split(",", 1)[0] for _, op, arg in writer
                if op == "movi" and arg.endswith(", 1")), "")
    if (flag_size != 1 or not all((write_pointer, read_pointer, one))
            or not any(op == "s8i" and arg == f"{one}, {write_pointer}, 0" for _, op, arg in writer)
            or not any(op == "l8ui" and arg == f"a2, {read_pointer}, 0" for _, op, arg in reader)):
        raise ValueError("Linked BLE constructor and Arduino guard do not set and read the same flag")

    array_walk = instructions("__libc_init_array")
    if (not all(any(op == "l32r" and references(arg, addr) for _, op, arg in array_walk)
                for addr in (start, end))
            or not {"addx4", "l32i", "callx8"} <= {op for _, op, _ in array_walk}):
        raise ValueError("Startup constructor walker does not reference the flashed array")
    startup = instructions("start_cpu0_default")
    if call_at(startup, "__libc_init_array") >= call_at(startup, "esp_startup_start_app"):
        raise ValueError("SDK starts the application before running constructors")
    scheduler = instructions("esp_startup_start_app")
    task_create = call_at(scheduler, "xTaskCreatePinnedToCore")
    if not any(references(arg, address("main_task")) for _, _, arg in scheduler[:task_create]):
        raise ValueError("SDK scheduler does not bind the audited startup task")
    for caller, callee in (
        ("main_task", "__wrap_app_main"), ("__wrap_app_main", "app_main"),
        ("app_main", "__wrap_initArduino"), ("__wrap_initArduino", "initArduino"),
    ):
        call_at(instructions(caller), callee)
    init = instructions("initArduino")
    guard = call_at(init, "bleInUse")
    _, jump, arg = init[guard + 1]
    target = re.fullmatch(r"a10, ([0-9a-f]+) <[^>]+>", arg)
    release = guard + 2 + call_at(init[guard + 2:], "btMemRelease")
    if (jump != "bnez" or not target or int(target[1], 16) <= init[release][0]
            or not any(op == "movi" and arg == "a10, 1" for _, op, arg in init[guard + 2:release])):
        raise ValueError("Arduino does not skip BLE memory release when the reservation flag is set")
    return {
        "constructor": f"0x{constructor:x}", "array_slot": entries.index(constructor),
        "array_entries": len(entries), "flag": f"0x{flag:x}",
        "constructor_call_before_app_start": True, "flag_skips_ble_memory_release": True,
    }


def check_release_profile(build):
    config = json.loads((build / "config/sdkconfig.json").read_text())
    if (config.get("ESP32S3_UNIVERSAL_MAC_ADDRESSES_TWO") is not True
            or config.get("ESP_MAC_UNIVERSAL_MAC_ADDRESSES") != 2
            or config.get("ESP_DEFAULT_CPU_FREQ_MHZ") != 240):
        raise ValueError("Release requires the shipping S3 Bluetooth address and 240 MHz clock")
    forbidden = {"LITCH_PANIC_DIAGNOSTIC", "LITCH_BOOT_ENTRY_DIAGNOSTIC",
                 "LITCH_NIMBLE_HOST_BUDGET_DIAGNOSTIC", "LITCH_MAX_ENABLE_S3_PIE",
                 "LITCH_CLASSIC_LEVEL11_MS"}
    for entry in json.loads((build / "compile_commands.json").read_text()):
        arguments = iter(entry.get("arguments") or shlex.split(entry["command"]))
        for token in arguments:
            if token.startswith("-D"):
                name = (token[2:] or next(arguments)).partition("=")[0]
                if name in forbidden or name.startswith("LITCH_PRIVATE_"):
                    raise ValueError(f"Non-production firmware definition: {name}")
    return {"bluetooth_base_offset": 1, "cpu_mhz": 240, "engine": "scalar"}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("build", type=Path)
    parser.add_argument("--legacy-partitions", type=Path,
                        help="Also compare against a supplied shipping partition table")
    parser.add_argument("--release", action="store_true", help="Require the shipping Bluetooth address and scalar board profile")
    parser.add_argument("--nm", default="xtensa-esp32s3-elf-nm")
    args = parser.parse_args()
    app = args.build / "litch_esp32s3"
    binary = app.with_suffix(".bin").read_bytes()
    inspection = inspect_firmware_bytes_with_policy(binary)
    if binary[2:4] != bytes((2, 0x3F)):
        raise ValueError("The boot image header did not retain the S3 DIO transport, 80 MHz and 8 MB")
    if any(path in binary for path in (b"/private/tmp/", b"/Users/", b"/home/")):
        raise ValueError("The app image embeds a host build path")
    if (inspection.boot_policy.status != FirmwareBootPolicyStatus.KNOWN
            or inspection.boot_policy.epoch != 2):
        raise ValueError("The app did not retain the SDK trial/rollback policy")
    partitions = (args.build / "partition_table/partition-table.bin").read_bytes()
    partition_sha = hashlib.sha256(partitions).hexdigest()
    if partition_sha != SHIPPING_PARTITIONS_SHA256:
        raise ValueError("The native and shipping partition tables differ")
    if args.legacy_partitions and partitions != args.legacy_partitions.read_bytes():
        raise ValueError("The supplied partition table differs from the native table")
    descriptor = binary[32:32 + 256]
    def field(start):
        return descriptor[start:start + 32].split(b"\0", 1)[0].decode()

    version, project, idf = field(16), field(48), field(112)
    # The SDK reports its dirty state because the pinned NVS source overlay is applied in place.
    expected_version = firmware_version((ROOT / HEADER).read_text())
    if (version, project, idf, descriptor[181]) != (expected_version, "litch_esp32s3", "v6.1.1-dirty", 1):
        raise ValueError("Unexpected version, IDF or QIO mode in the app descriptor")
    elf = app.with_suffix(".elf")
    if descriptor[144:176] != hashlib.sha256(elf.read_bytes()).digest():
        raise ValueError("App descriptor does not bind this ELF")
    symbols = subprocess.check_output(
        [args.nm, "-S", "--defined-only", str(elf)], text=True)
    counts = {name: 0 for name in REQUIRED_SYMBOLS}
    setup_count_bytes = None
    for line in symbols.splitlines():
        if not line:
            continue
        columns = line.split()
        name = columns[-1]
        if name in counts:
            counts[name] += 1
        if name == "_usbd_queued_setup":
            setup_count_bytes = int(columns[1], 16)
    if any(count != 1 for count in counts.values()):
        raise ValueError(f"Unexpected policy symbol counts: {counts}")
    if setup_count_bytes != 4:
        raise ValueError("The linked TinyUSB SETUP counter is not the qualified atomic width")
    print(json.dumps({
        "artifact": asdict(inspection.metadata),
        "boot_policy": asdict(inspection.boot_policy),
        "version": version, "project": project, "idf": idf,
        **({"release_profile": check_release_profile(args.build)} if args.release else {}),
        "partitions_match": True, "partition_table_sha256": partition_sha,
        "single_providers": counts,
        "tinyusb_setup_count_bytes": setup_count_bytes,
        "nvs_startup_calls_verified": check_startup_nvs(args.build, args.nm),
        "ble_memory_reservation": check_ble_memory_reservation(binary, elf, args.nm, symbols),
        "recovery_and_rollback_link_inputs": check_link_inputs(args.build),
    }, indent=2, default=str))


if __name__ == "__main__":
    main()
