#!/usr/bin/env bash

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/../.." && pwd)"
OUTPUT_ROOT="${FW_RELEASE_OUTPUT_ROOT:-$REPO_ROOT/build/fw_release}"
ARTIFACT_TOOL="$SCRIPT_DIR/firmware_artifact.py"

usage() {
  cat <<'EOF'
Usage:
  tools/release/prepare_firmware_release.sh [--channel stable|beta] [--env litch-esp32s3] [--notes-count N] [--version VERSION] [--public-base-url URL]

Examples:
  tools/release/prepare_firmware_release.sh --channel stable --env litch-esp32s3
  tools/release/prepare_firmware_release.sh --channel beta --version 1.0.6

Outputs include:
  - Permanent S3 aliases: firmware.bin/version.md or firmware_beta.bin/version_beta.md
  - SHA-addressed immutable firmware, notes and matching source/relink materials
  - manifest.json or manifest_beta.json (schema 1, generated last)
EOF
}

log() {
  echo "[fw-release] $*"
}

channel="stable"
env_name="litch-esp32s3"
notes_count="20"
forced_version=""
public_base_url="https://updates.foxieproducts.com/fw"

while [[ $# -gt 0 ]]; do
  case "$1" in
    --channel)
      channel="$2"
      shift 2
      ;;
    --env)
      env_name="$2"
      shift 2
      ;;
    --notes-count)
      notes_count="$2"
      shift 2
      ;;
    --version)
      forced_version="$2"
      shift 2
      ;;
    --public-base-url)
      public_base_url="$2"
      shift 2
      ;;
    -h|--help)
      usage
      exit 0
      ;;
    *)
      echo "Unknown argument: $1" >&2
      usage
      exit 1
      ;;
  esac
done

if [[ "$channel" != "stable" && "$channel" != "beta" ]]; then
  echo "--channel must be stable or beta" >&2
  exit 1
fi

if [[ "$env_name" != litch-esp32s3 ]]; then
  echo "Release firmware requires the native litch-esp32s3 production target." >&2
  exit 1
fi

cd "$REPO_ROOT"
release_version=$(python3 "$SCRIPT_DIR/release_identity.py" check --product firmware --root "$REPO_ROOT" |
  python3 -c 'import json,sys; print(json.load(sys.stdin)["version"])')
if [[ -n "$forced_version" && "$forced_version" != "$release_version" ]]; then
  echo "--version must match the reserved firmware source version ($release_version)." >&2
  exit 1
fi
temporary=$(mktemp -d)
trap 'rm -rf -- "$temporary"' EXIT
log "Building the native ESP32-S3 firmware and its matching source"
"$SCRIPT_DIR/build_native_candidate.sh" --source-sha "$(git rev-parse HEAD)" --output "$temporary/native"
build_bin="$temporary/native/firmware.bin"
bundles=("$temporary/native"/firmware_compliance_*.tar.gz)
[[ ${#bundles[@]} == 1 && -f "${bundles[0]}" ]] || { echo "Expected one corresponding-source bundle." >&2; exit 1; }
bundle="${bundles[0]}"
artifact_sha="$(python3 "$ARTIFACT_TOOL" inspect --firmware "$build_bin" --field sha256)"

if [[ "$channel" == "stable" ]]; then
  tag_prefix="fw-stable-"
  firmware_alias="firmware.bin"
  notes_alias="version.md"
  manifest_name="manifest.json"
else
  tag_prefix="fw-beta-"
  firmware_alias="firmware_beta.bin"
  notes_alias="version_beta.md"
  manifest_name="manifest_beta.json"
fi

short_sha="$(git rev-parse --short HEAD)"
build_time_utc="$(date -u +"%Y-%m-%dT%H:%M:%SZ")"
last_tag="$(git tag --list "${tag_prefix}*" --sort=-creatordate | head -n 1 || true)"
if [[ -n "$last_tag" ]]; then
  log_args=("$last_tag..HEAD")
else
  log_args=(--max-count="$notes_count" HEAD)
fi

release_dir="$OUTPUT_ROOT/$channel"
mkdir -p "$release_dir"
firmware_alias_path="$release_dir/$firmware_alias"
notes_alias_path="$release_dir/$notes_alias"
manifest_path="$release_dir/$manifest_name"

cp "$build_bin" "$firmware_alias_path"

{
  echo "# Litch Firmware $(echo "$channel" | tr '[:lower:]' '[:upper:]')"
  echo
  echo "Version: $release_version"
  echo "Build UTC: $build_time_utc"
  echo "Git SHA: $short_sha"
  echo "Build target: ESP32-S3, ESP-IDF 6.1.1, Xtensa GCC 15.2.0"
  if [[ -n "$last_tag" ]]; then
    echo "Base tag: $last_tag"
  else
    echo "Base tag: none"
  fi
  echo
  echo "## Changes"
  git log --no-merges --pretty='- %h %s' "${log_args[@]}"
} > "$notes_alias_path"

notes_sha="$(python3 "$ARTIFACT_TOOL" inspect-notes --notes "$notes_alias_path" --field sha256)"
name_field() {
  python3 "$ARTIFACT_TOOL" name \
    --channel "$channel" \
    --version "$release_version" \
    --sha256 "$artifact_sha" \
    --notes-sha256 "$notes_sha" \
    --field "$1"
}

firmware_immutable="$(name_field firmware_immutable)"
notes_immutable="$(name_field notes_immutable)"
firmware_immutable_path="$release_dir/$firmware_immutable"
notes_immutable_path="$release_dir/$notes_immutable"
cp "$firmware_alias_path" "$firmware_immutable_path"
cp "$notes_alias_path" "$notes_immutable_path"

# Remove obsolete path-bearing metadata from older local preparations.
rm -f "$release_dir/manifest.txt"

# Keep the same native source notice and asset naming as official candidate admission.
cp "$bundle" "$release_dir/"
source_notice=$(PYTHONPATH="$SCRIPT_DIR" python3 - "$bundle" "$release_dir" "$public_base_url" <<'PYNOTICE'
from pathlib import Path
import sys
from official_candidate import compliance_notice, sha256

bundle, output, base_url = sys.argv[1:]
notice = compliance_notice({"filename": Path(bundle).name, "build_system": "idf6"}, base_url.rstrip("/"))
path = Path(output) / f"firmware_notices_{sha256(notice)}.md"
path.write_bytes(notice)
print(path)
PYNOTICE
)

# The manifest is generated only after every file it names exists locally.
python3 "$ARTIFACT_TOOL" create-manifest \
  --firmware "$firmware_alias_path" \
  --notes "$notes_alias_path" \
  --channel "$channel" \
  --version "$release_version" \
  --public-base-url "$public_base_url" \
  --source-notice "$source_notice" \
  --output "$manifest_path"
python3 "$ARTIFACT_TOOL" verify \
  --firmware "$firmware_immutable_path" \
  --notes "$notes_immutable_path" \
  --manifest "$manifest_path" \
  --source-notice "$source_notice" \
  --manifest-url "${public_base_url%/}/$manifest_name"

log "Prepared verified ESP32-S3 firmware artifacts"
log "Permanent firmware alias: $firmware_alias_path"
log "Permanent version alias: $notes_alias_path"
log "Immutable firmware: $firmware_immutable_path"
log "Immutable notes: $notes_immutable_path"
log "Schema-1 manifest: $manifest_path"
