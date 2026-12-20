#!/bin/sh
# Dart resolves the C ABI in the executable that actually ships on the phone.
set -eu
input=${1:?Pass a Runner executable, .xcarchive or .ipa}
case "$input" in
    *.xcarchive) runner="$input/Products/Applications/Runner.app/Runner" ;;
    *.app) runner="$input/Runner" ;;
    *.ipa)
        runner=$(mktemp "${TMPDIR:-/tmp}/litch-ipa-executable.XXXXXXXX")
        trap 'rm -f "$runner"' EXIT
        python3 - "$input" "$runner" <<'PY'
import plistlib
import re
import shutil
import sys
import zipfile

with zipfile.ZipFile(sys.argv[1]) as package:
    infos = [name for name in package.namelist() if re.fullmatch(r"Payload/[^/]+\.app/Info\.plist", name)]
    if len(infos) != 1:
        sys.exit("error: expected one main application in the IPA")
    info = plistlib.loads(package.read(infos[0]))
    executable = info["CFBundleExecutable"]
    if info["CFBundleIdentifier"] != "com.foxieproducts.litchMobile" or "/" in executable:
        sys.exit("error: unexpected Litch IPA application identity or executable")
    member = infos[0].rsplit("/", 1)[0] + "/" + executable
    if package.namelist().count(member) != 1:
        sys.exit("error: expected one main executable in the IPA")
    with package.open(member) as source, open(sys.argv[2], "wb") as target:
        shutil.copyfileobj(source, target)
PY
        ;;
    *) runner="$input" ;;
esac
architectures=$(xcrun lipo -archs "$runner")
for arch in $architectures; do
    exports=$(xcrun dyld_info -arch "$arch" -exports "$runner")
    for name in abi_version policy_id create destroy submit submit_v2 poll stop; do
        if ! printf '%s\n' "$exports" | awk -v required="_litch_hint_$name" '
            $2 == required { found = 1 }
            END { exit !found }
        '; then
            echo "error: $runner ($arch) is missing dynamic export _litch_hint_$name" >&2
            exit 1
        fi
    done
done
echo "Verified all eight Litch native engine exports in $input ($architectures)"
