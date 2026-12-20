#!/bin/bash
set -euo pipefail

if [[ $# != 2 ]]; then
    echo "Usage: $0 ARCHIVE.xcarchive EXPORT_DIRECTORY" >&2
    exit 2
fi

scripts=$(cd "$(dirname "$0")" && pwd)
archive=$1
destination=$2
"$scripts/verify_litch_hint_exports.sh" "$archive"
staging=$(mktemp -d "${TMPDIR:-/tmp}/litch-ipa-export.XXXXXXXX")
trap 'rm -rf "$staging"' EXIT
xcodebuild -exportArchive -archivePath "$archive" \
    -exportOptionsPlist "$scripts/../AppStoreExportOptions.plist" -exportPath "$staging"

shopt -s nullglob
packages=("$staging"/*.ipa)
if ((${#packages[@]} == 0)); then
    echo "error: Xcode produced no IPA" >&2
    exit 1
fi
for package in "${packages[@]}"; do
    "$scripts/verify_litch_hint_exports.sh" "$package"
done
mkdir -p "$destination"
ditto "$staging" "$destination"
