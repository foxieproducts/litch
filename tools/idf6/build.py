"""Build the native scalar Litch SDK 6 qualification image from pinned sources."""

import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
from urllib.request import urlopen


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path.insert(0, str(ROOT))

from tools.idf6 import harden_nimble_repeat_pairing as hardening
from tools.idf6.verify_litch_max import verify_native_source_manifest, verify_snapshot


NVS_PAGE_SOURCE = "components/nvs_flash/src/nvs_page.cpp"
NVS_PAGE_UNPATCHED_SHA256 = "e77a3cb5c9baa6011df2a0cb0053d7f84a003ac1d26d0a7845beadcfaefbfd49"
NVS_PAGE_PATCHED_SHA256 = "f01e4d8929403f4765ad8dbd3621b22e2bab4583da4b34c22ba4d60674e8af06"
DEPENDENCIES = tuple(
    (item["archive"], item["url"], item["sha256"], item["directory"])
    for item in json.loads((HERE / "dependencies.json").read_text())["archives"]
)


def sha256(path):
    digest = hashlib.sha256()
    with path.open("rb") as source:
        for chunk in iter(lambda: source.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def acquire(work, cache, online):
    sources = work / "source-components"
    sources.mkdir()
    result = {}
    for name, url, digest, directory in DEPENDENCIES:
        archive = cache / name
        if not archive.exists():
            if not online:
                raise ValueError(f"Missing pinned archive in offline cache: {archive}")
            with tempfile.NamedTemporaryFile(dir=cache, prefix=name + ".", delete=False) as target:
                pending = Path(target.name)
                try:
                    with urlopen(url, timeout=45) as response:
                        shutil.copyfileobj(response, target)
                    target.close()
                    if sha256(pending) != digest:
                        raise ValueError(f"Downloaded archive has unexpected SHA-256: {name}")
                    pending.replace(archive)
                finally:
                    pending.unlink(missing_ok=True)
        if sha256(archive) != digest:
            raise ValueError(f"Cached archive has unexpected SHA-256: {archive}")
        command = ["unzip", "-q", str(archive), "-d", str(sources)] if archive.suffix == ".zip" else [
            "tar", "-xf", str(archive), "-C", str(sources)]
        subprocess.run(command, check=True)
        path = sources / directory
        if not path.is_dir():
            raise ValueError(f"Pinned archive has no expected source root: {path}")
        result[name] = path
    return tuple(result.values())


def replace_once(path, original, replacement):
    data = path.read_text()
    if data.count(original) != 1:
        raise ValueError(f"Pinned adaptation site is missing or ambiguous: {path}")
    path.write_text(data.replace(original, replacement, 1))


def prepare_startup_nvs(components):
    targets = {
        "arduino/cores/esp32/esp32-hal-misc.c": (
            "c9475a348899cd3c1771823bcaf6e666c7b3f430ebb7cc9a940a0debbdbf5f30",
            "b14460eda33d64e0bb4ac4dac7fbbe70e39ade75badd25cbde0e7754c6893bcc",
        ),
        "litch_nimble/src/NimBLEDevice.cpp": (
            "41d94c5f45bea9f7285b167088330d8954286225257cb3f1e2f36f59b4f16b59",
            "aaa1555c0ae64b13f12be66ccae19f9a97ef4abc4ed1cce87545a46bddf105ca",
        ),
    }
    for name, (before, _) in targets.items():
        if sha256(components / name) != before:
            raise ValueError(f"Unexpected source before the startup fixes: {name}")
    subprocess.run(["git", "apply", "--unidiff-zero", HERE / "nvs-startup.patch"],
                   cwd=components, check=True)
    for name, (_, after) in targets.items():
        if sha256(components / name) != after:
            raise ValueError(f"Unexpected source after the startup fixes: {name}")


def prepare_sdk_nvs(idf):
    source = idf / NVS_PAGE_SOURCE
    if sha256(source) != NVS_PAGE_UNPATCHED_SHA256:
        raise ValueError("Unexpected ESP-IDF NVS page source before the recovery fix")
    subprocess.run(["git", "apply", HERE / "nvs-chunk-recovery.patch"], cwd=idf, check=True)
    if sha256(source) != NVS_PAGE_PATCHED_SHA256:
        raise ValueError("Unexpected ESP-IDF NVS page source after the recovery fix")


def prepare_nimble(package, work):
    hosts = "src/nimble/nimble/host"
    paths = (
        ("src/NimBLEDevice.cpp", None),
        ("src/NimBLEServer.cpp", hardening.WriteHardenedSource),
        (hosts + "/src/ble_att.c", hardening.WriteObservedAttSource),
        (hosts + "/src/ble_att_cmd.c", hardening.WriteObservedAttSource),
        (hosts + "/src/ble_att_svr.c", hardening.WriteObservedAttSource),
        (hosts + "/src/ble_l2cap.c", hardening.WriteObservedAttSource),
        (hosts + "/src/ble_gap.c", hardening.WriteHardenedGapSource),
        (hosts + "/src/ble_gatts.c", hardening.WriteHardenedGattsSource),
        (hosts + "/src/ble_hs_hci.c", hardening.WriteObservedAttSource),
        (hosts + "/src/ble_sm.c", hardening.WriteHardenedSmSource),
        (hosts + "/store/config/src/ble_store_config.c", hardening.WriteHardenedConfigSource),
        (hosts + "/store/config/src/ble_store_nvs.c", hardening.WriteHardenedNvsSource),
        (hosts + "/src/ble_store_util.c", hardening.WriteHardenedUtilSource),
    )
    arguments = {
        hardening.WriteHardenedNvsSource: [HERE / "litch_nimble_security_store.inc"],
        hardening.WriteHardenedConfigSource: [HERE / "litch_nimble_add_rollback.inc"],
    }
    for relative, generate in paths:
        target = package / relative
        extra = [target.name] if generate == hardening.WriteObservedAttSource else arguments.get(generate, [])
        if generate is None:
            target.write_bytes(hardening.HardenDeviceSource(target.read_bytes()))
        else:
            target.write_bytes(generate(package, work, *extra).read_bytes())
    shutil.copyfile(HERE / "litch_nimble_security_store.inc",
                    package / hosts / "store/config/src/litch_nimble_security_store.inc")

    generated = tuple(path for path, _ in paths)
    sources = sorted(str(path.relative_to(package)) for path in (package / "src").rglob("*")
                     if path.suffix in (".c", ".cpp") and str(path.relative_to(package)) not in generated)
    sources.extend(generated)
    roots = "\n".join(f'    "{path}"' for path in sources)
    include_file = HERE / "nimble_header_roots.cmake"
    shutil.copyfile(include_file, package / include_file.name)
    (package / "CMakeLists.txt").write_text(
        f"set(nimble_sources\n{roots}\n)\n"
        """include(${CMAKE_CURRENT_LIST_DIR}/nimble_header_roots.cmake)
idf_component_register(SRCS ${nimble_sources} INCLUDE_DIRS ${litch_nimble_header_roots}
    REQUIRES bt nvs_flash esp_timer mbedtls PRIV_REQUIRES arduino)
target_include_directories(${COMPONENT_LIB} PRIVATE "${LITCH_SOURCE_ROOT}/include")
target_compile_definitions(${COMPONENT_LIB} PUBLIC
    MYNEWT_VAL_BLE_STORE_MAX_CSFCS=3 MYNEWT_VAL_BLE_HS_LOG_LVL=5)
target_compile_options(${COMPONENT_LIB} PRIVATE "$<$<COMPILE_LANGUAGE:CXX>:-std=gnu++17>")
set_target_properties(${COMPONENT_LIB} PROPERTIES
    CXX_STANDARD 17 CXX_STANDARD_REQUIRED YES CXX_EXTENSIONS YES)
""")


def prepare(work, cache, online):
    idf, arduino, builder, tinyusb, littlefs, nimble, arduino_json = acquire(work, cache, online)
    prepare_sdk_nvs(idf)
    arduino = arduino.rename(arduino.with_name("arduino"))
    (arduino / "variants/litch_esp32s3").symlink_to(ROOT / "variants/litch_esp32s3")
    usb = builder / "components/arduino_tinyusb"
    (usb / "tinyusb").symlink_to(tinyusb)
    replace_once(usb / "include/tusb_config.h",
                 "#define CFG_TUH_ENABLED             CFG_TUD_ENABLED",
                 "#define CFG_TUH_ENABLED             0")
    device_core = tinyusb / "src/device/usbd.c"
    usb_patch = HERE / "tinyusb-reset-setup.patch"
    if sha256(device_core) != "57c586c9f775fad05e3414f0e0753d38df5c9f64177e6bdf587b08f74e4187e2":
        raise ValueError("Unexpected TinyUSB device core before the Litch fix")
    subprocess.run(["git", "apply", str(usb_patch)], cwd=tinyusb, check=True)
    if sha256(device_core) != "8749c921eba40b54853800be22450fe31be0aad4a05ac1534515a1e70b45d772":
        raise ValueError("Unexpected TinyUSB device core after the Litch fix")

    littlefs = littlefs.rename(littlefs.with_name("joltwallet__littlefs"))
    nimble = nimble.rename(nimble.with_name("litch_nimble"))
    prepare_nimble(nimble, work)
    prepare_startup_nvs(nimble.parent)
    bt, hid = (shutil.copytree(idf / f"components/{name}", nimble.with_name(name), symlinks=True)
               for name in ("bt", "esp_hid"))
    bt_cmake = bt / "CMakeLists.txt"
    replace_once(bt_cmake,
                 "    add_subdirectory(host/nimble)\n    list(APPEND srcs ${nimble_host_srcs})\n"
                 "    list(APPEND include_dirs ${nimble_host_include_dirs})\n",
                 "    # Litch links the existing hardened NimBLE host component.\n")
    replace_once(bt_cmake, "    set_nimble_host_compile_flags()\n", "")
    replace_once(bt_cmake, 'idf_component_register(SRCS "${srcs}"',
                 '''include("${CMAKE_CURRENT_LIST_DIR}/../litch_nimble/nimble_header_roots.cmake")
foreach(root IN LISTS litch_nimble_header_roots)
    list(APPEND include_dirs "${CMAKE_CURRENT_LIST_DIR}/../litch_nimble/${root}")
endforeach()
idf_component_register(SRCS "${srcs}"''')
    replace_once(hid / "CMakeLists.txt", "    if(CONFIG_BT_NIMBLE_ENABLED)",
                 "    if(CONFIG_BT_NIMBLE_ENABLED AND NOT LITCH_IDF_BT_COMPONENT)")
    return idf, {"ARDUINO_COMPONENT": arduino, "TINYUSB_COMPONENT": usb,
                 "LITTLEFS_COMPONENT": littlefs, "NIMBLE_COMPONENT": nimble,
                 "IDF_BT_COMPONENT": bt, "IDF_HID_COMPONENT": hid, "ARDUINO_JSON": arduino_json}


def source_tree_records(root, *, allow_project_variant=False):
    root = Path(root)
    if root.is_symlink() or not root.is_dir():
        raise ValueError("Arduino source overlay must be an ordinary directory")
    root = root.resolve()
    records = {}
    for path in sorted(root.rglob("*")):
        if path.is_symlink():
            if (allow_project_variant and path.relative_to(root).as_posix() ==
                    "variants/litch_esp32s3"):
                continue
            raise ValueError("Arduino source overlay cannot contain symlinks")
        if not path.is_file():
            continue
        relative = path.relative_to(root).as_posix()
        if any(part in (".", "..", ".git", ".cache", "build", "__pycache__")
               for part in Path(relative).parts):
            raise ValueError("Arduino source overlay contains generated or unsafe paths")
        records[relative] = {
            "mode": "100755" if path.stat().st_mode & 0o111 else "100644",
            "sha256": sha256(path),
        }
    return records


def apply_component_overlay(component_root, source_root, manifest_path):
    component_root = Path(component_root)
    source_root = Path(source_root)
    if component_root.is_symlink() or source_root.is_symlink():
        raise ValueError("Arduino source overlay roots cannot be symlinks")
    component_root = component_root.resolve()
    source_root = source_root.resolve()
    manifest_path = Path(manifest_path)
    if manifest_path.is_symlink():
        raise ValueError("Arduino source overlay manifest cannot be a symlink")
    try:
        manifest = json.loads(Path(manifest_path).read_text())
    except (OSError, json.JSONDecodeError) as error:
        raise ValueError("Arduino source overlay manifest is unreadable") from error
    if (not isinstance(manifest, dict) or set(manifest) != {
            "schema_version", "component", "archive", "archive_sha256", "files"}
            or manifest["schema_version"] != 1
            or manifest["component"] != "ARDUINO_COMPONENT"):
        raise ValueError("Arduino source overlay manifest is invalid")
    original = source_tree_records(component_root, allow_project_variant=True)
    expected = manifest["files"]
    if original != expected:
        raise ValueError("prepared Arduino source no longer matches its pinned baseline manifest")
    modified = source_tree_records(source_root)
    if set(modified) != set(expected):
        raise ValueError("modified Arduino source must preserve the admitted file set")
    changed = [name for name in sorted(expected) if modified[name] != expected[name]]
    if not changed:
        raise ValueError("Arduino source overlay contains no changed source files")
    for name in sorted(expected):
        if modified[name]["mode"] != expected[name]["mode"]:
            raise ValueError("modified Arduino source must preserve admitted file modes")
    for name in changed:
        source = source_root / name
        target = component_root / name
        if target.is_symlink() or not target.is_file():
            raise ValueError("Arduino source overlay target is not a regular prepared source file")
        shutil.copyfile(source, target)
    return {"archive": manifest["archive"], "archive_sha256": manifest["archive_sha256"],
            "changed_files": [{"path": name, **modified[name]} for name in changed]}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--work", type=Path, required=True, help="New temporary build directory")
    parser.add_argument("--cache", type=Path, required=True, help="Pinned source archive cache")
    parser.add_argument("--online", action="store_true", help="Download missing pinned archives")
    parser.add_argument("--prepare-only", action="store_true")
    parser.add_argument("--source-manifest", type=Path,
                        help="Explicit portable source manifest for the compliance bundle only")
    parser.add_argument("--source-sha", default="HEAD",
                        help="Firmware source commit to verify (default: HEAD)")
    parser.add_argument("--arduino-source", type=Path,
                        help="Explicit source overlay for the pinned Arduino-ESP32 component")
    parser.add_argument("--arduino-source-manifest", type=Path,
                        help="Hash/mode manifest for the pinned Arduino component baseline")
    parser.add_argument("--idf-python", type=Path, default=Path(sys.executable),
                        help="Python in the activated ESP-IDF environment (default: this interpreter)")
    parser.add_argument("--xtensa-bin", type=Path,
                        help="Espressif Xtensa compiler directory (default: find it on PATH)")
    parser.add_argument("--ninja", type=Path, help="Optional explicit Ninja executable")
    parser.add_argument("--jobs", type=int, default=6, help="Parallel compiler jobs")
    args = parser.parse_args()
    work, cache = args.work.resolve(), args.cache.resolve()
    if work.is_relative_to(ROOT) or cache.is_relative_to(ROOT):
        raise ValueError("Use temporary build and dependency directories outside the checkout")
    if not args.prepare_only and args.xtensa_bin is None:
        compiler = shutil.which("xtensa-esp32s3-elf-gcc")
        if compiler is None:
            parser.error("activate the ESP-IDF 6.1.1 environment or supply --xtensa-bin")
        args.xtensa_bin = Path(compiler).parent
    if args.jobs < 1:
        parser.error("--jobs must be positive")
    if (args.arduino_source is None) != (args.arduino_source_manifest is None):
        parser.error("--arduino-source and --arduino-source-manifest must be supplied together")
    source_manifest = None
    if args.source_manifest is not None:
        source_manifest = json.loads(args.source_manifest.read_text())
        if source_manifest.get("source_sha") != args.source_sha:
            parser.error("--source-sha does not match the portable source manifest")
    if not args.prepare_only:
        engine = (verify_native_source_manifest(ROOT, args.source_manifest, args.source_sha)
                  if args.source_manifest is not None
                  else verify_snapshot(ROOT, args.source_sha))
        print(f"Verified Litch-Max {engine['commit']}", flush=True)
    cache.mkdir(parents=True, exist_ok=True)
    work.mkdir(parents=True)
    idf, components = prepare(work, cache, args.online)
    overlay_receipt = None
    if args.arduino_source is not None:
        overlay_receipt = apply_component_overlay(components["ARDUINO_COMPONENT"],
                                                  args.arduino_source,
                                                  args.arduino_source_manifest)
        (work / "arduino-source-overlay.json").write_text(
            json.dumps(overlay_receipt, indent=2, sort_keys=True) + "\n")
    if args.prepare_only:
        print(f"Prepared pinned sources in {work}")
        return

    python = args.idf_python.absolute()
    tool_dirs = [str(python.parent), str(args.xtensa_bin.resolve())]
    if args.ninja:
        tool_dirs.append(str(args.ninja.resolve().parent))
    epoch = (str(source_manifest["source_date_epoch"]) if source_manifest is not None else
             subprocess.check_output(["git", "show", "-s", "--format=%ct", args.source_sha],
                                     cwd=ROOT, text=True).strip())
    env = os.environ | {
        "IDF_PATH": str(idf), "IDF_TARGET": "esp32s3", "ESP_IDF_VERSION": "6.1.1",
        "IDF_COMPONENT_MANAGER": "0", "IDF_PYTHON_ENV_PATH": str(python.parents[1]),
        "SOURCE_DATE_EPOCH": epoch, "PYTHONPYCACHEPREFIX": str(work / "pycache"),
        "PATH": os.pathsep.join([*tool_dirs, os.environ["PATH"]]),
    }
    configure = [f"SDKCONFIG={work / 'sdkconfig'}",
                 *(f"LITCH_{name}={path}" for name, path in components.items())]
    if args.ninja:
        configure.append(f"CMAKE_MAKE_PROGRAM={args.ninja.resolve()}")
    subprocess.run(
        [python, idf / "tools/idf.py", "-C", HERE, "-B", work / "build",
         *[argument for value in configure for argument in ("-D", value)], "reconfigure"],
        env=env, check=True)
    ninja = args.ninja.resolve() if args.ninja else "ninja"
    subprocess.run([ninja, "-C", work / "build", "-j", str(args.jobs), "-d", "keeprsp"],
                   env=env, check=True)


if __name__ == "__main__":
    main()
