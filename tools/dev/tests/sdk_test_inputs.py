"""Resolve the repository-pinned sources used by standalone SDK fixtures."""

from __future__ import annotations

import json
import os
from pathlib import Path
import re


def pinned_idf_path(project_root: Path, explicit: Path | None = None) -> Path:
    configured = explicit or (
        Path(os.environ["IDF_PATH"]) if os.environ.get("IDF_PATH") else None
    )
    if configured is None:
        raise ValueError(
            "set IDF_PATH to the pinned ESP-IDF 6.1.1 source tree or pass --idf-path"
        )
    root = configured.expanduser().resolve()
    dependencies = project_root / "tools/idf6/dependencies.json"
    pins = json.loads(dependencies.read_text(encoding="utf-8"))
    idf_pin = next(
        (item for item in pins.get("archives", []) if item.get("name") == "esp-idf"),
        None,
    )
    if idf_pin is None or not isinstance(idf_pin.get("version"), str):
        raise ValueError(f"cannot read pinned ESP-IDF version from {dependencies}")
    version = idf_pin["version"]
    version_file = root / "tools/cmake/version.cmake"
    try:
        version_text = version_file.read_text(encoding="utf-8")
    except OSError as error:
        raise ValueError(f"ESP-IDF source tree is missing {version_file}") from error
    parts = re.findall(r"set\(IDF_VERSION_(?:MAJOR|MINOR|PATCH)\s+(\d+)\)", version_text)
    if ".".join(parts) != version:
        raise ValueError(
            f"ESP-IDF source version mismatch: expected {version}, found {'.'.join(parts)}"
        )
    return root


def idf_include_paths(idf_root: Path) -> list[Path]:
    components = idf_root / "components"
    relatives = (
        "esp_hw_support/include",
        "esp_hw_support/include/hal",
        "esp_rom/include",
        "esp_common/include",
        "esp_hal_gpio/include",
        "esp_hal_gpio/esp32s3/include",
        "hal/include",
        "soc/include",
        "soc/esp32s3/include",
        "soc/esp32s3/register",
        "ulp/ulp_fsm/include",
        "ulp/ulp_common/include",
    )
    paths = [components / relative for relative in relatives]
    missing = [str(path) for path in paths if not path.is_dir()]
    if missing:
        raise ValueError(
            "ESP-IDF source tree lacks fixture include directories: " + ", ".join(missing)
        )
    return paths


def arduinojson_include(project_root: Path, explicit: Path | None = None) -> Path:
    configured = explicit
    if configured is None and os.environ.get("LITCH_ARDUINOJSON_DIR"):
        configured = Path(os.environ["LITCH_ARDUINOJSON_DIR"])
    if configured is None:
        raise ValueError(
            "set LITCH_ARDUINOJSON_DIR to pinned ArduinoJson 6.21.5 source "
            "or pass --json-include"
        )
    source = configured.expanduser().resolve()
    include = source / "src" if (source / "src/ArduinoJson.h").is_file() else source
    version_header = include / "ArduinoJson/version.hpp"
    try:
        version_text = version_header.read_text(encoding="utf-8")
    except OSError as error:
        raise ValueError(f"ArduinoJson source header is missing: {version_header}") from error
    match = re.search(r'^#define ARDUINOJSON_VERSION "([^"]+)"', version_text, re.MULTILINE)
    dependencies = project_root / "tools/idf6/dependencies.json"
    pins = json.loads(dependencies.read_text(encoding="utf-8"))
    pin = next(
        (item for item in pins.get("archives", []) if item.get("name") == "ArduinoJson"),
        None,
    )
    expected = pin.get("version") if pin else None
    if expected is None or match is None or match.group(1) != expected:
        observed = match.group(1) if match else "unknown"
        raise ValueError(
            f"ArduinoJson source version mismatch: expected {expected or 'pinned version'}, "
            f"found {observed}"
        )
    return include


def pinned_tinyusb_path(project_root: Path, explicit: Path | None = None) -> Path:
    configured = explicit or (
        Path(os.environ["LITCH_TINYUSB_DIR"])
        if os.environ.get("LITCH_TINYUSB_DIR") else None
    )
    if configured is None:
        raise ValueError(
            "set LITCH_TINYUSB_DIR to the pinned TinyUSB source tree or pass --tinyusb-root"
        )
    root = configured.expanduser().resolve()
    pins = json.loads((project_root / "tools/idf6/dependencies.json").read_text(encoding="utf-8"))
    pin = next(
        (item for item in pins.get("archives", []) if item.get("name") == "tinyusb"),
        None,
    )
    if pin is None or root.name != pin.get("directory"):
        expected = pin.get("directory") if pin else "pinned TinyUSB source"
        raise ValueError(f"TinyUSB source directory mismatch: expected {expected}, found {root.name}")
    if not (root / "src/device/usbd.c").is_file():
        raise ValueError(f"TinyUSB source tree is incomplete: {root}")
    return root
