#!/bin/bash
# Called by Runner; output and CMake caches belong to Xcode's build directories.
set -euo pipefail

: "${SRCROOT:?Run from the Runner Xcode target}"
: "${PLATFORM_NAME:?Missing Xcode platform}"
: "${ARCHS:?Missing Xcode architectures}"
: "${CONFIGURATION:?Missing Xcode configuration}"
: "${DERIVED_FILE_DIR:?Missing Xcode intermediate directory}"
: "${BUILT_PRODUCTS_DIR:?Missing Xcode products directory}"
: "${IPHONEOS_DEPLOYMENT_TARGET:?Missing iOS deployment target}"

case "$PLATFORM_NAME" in
  iphoneos|iphonesimulator) ;;
  *) echo "error: Litch native engine requires iOS or iOS Simulator" >&2; exit 1 ;;
esac
case "$CONFIGURATION" in
  Debug*) build_type=Debug ;;
  Release*|Profile*) build_type=Release ;;
  *) echo "error: Unsupported Litch build configuration: $CONFIGURATION" >&2; exit 1 ;;
esac

cmake_bin="${LITCH_HINT_CMAKE:-}"
if [[ -z "$cmake_bin" ]]; then
  cmake_bin="$(command -v cmake || true)"
fi
if [[ -z "$cmake_bin" ]]; then
  for candidate in /opt/homebrew/bin/cmake /usr/local/bin/cmake; do
    if [[ -x "$candidate" ]]; then cmake_bin="$candidate"; break; fi
  done
fi
if [[ ! -x "$cmake_bin" ]]; then
  echo "error: CMake >= 3.20 is required. Install CMake or set LITCH_HINT_CMAKE to its executable." >&2
  exit 1
fi

source_dir="$SRCROOT/../native/litch_hint"
sdk_path="$(xcrun --sdk "$PLATFORM_NAME" --show-sdk-path)"
build_root="$DERIVED_FILE_DIR/litch_hint/$PLATFORM_NAME/$build_type"
mkdir -p "$build_root" "$BUILT_PRODUCTS_DIR"
archives=()
for arch in $ARCHS; do
  case "$PLATFORM_NAME/$arch" in
    iphoneos/arm64|iphonesimulator/arm64|iphonesimulator/x86_64) ;;
    *) echo "error: Unsupported Litch target: $PLATFORM_NAME/$arch" >&2; exit 1 ;;
  esac
  arch_dir="$build_root/$arch"
  "$cmake_bin" -S "$source_dir" -B "$arch_dir" -G "Unix Makefiles" \
    -DCMAKE_SYSTEM_NAME=iOS \
    -DCMAKE_OSX_SYSROOT="$sdk_path" \
    -DCMAKE_OSX_ARCHITECTURES="$arch" \
    -DCMAKE_OSX_DEPLOYMENT_TARGET="$IPHONEOS_DEPLOYMENT_TARGET" \
    -DCMAKE_BUILD_TYPE="$build_type" \
    -DCMAKE_ARCHIVE_OUTPUT_DIRECTORY="$arch_dir/lib" \
    -DLITCH_HINT_SHARED=OFF -DBUILD_TESTING=OFF
  "$cmake_bin" --build "$arch_dir" --target litch_hint --parallel 1

  # Static-library target dependencies are not folded into their parent archive.
  # Merge the two explicitly; never combine device and simulator slices.
  merged="$arch_dir/liblitch_hint_combined.a"
  xcrun --sdk "$PLATFORM_NAME" libtool -static -o "$merged" \
    "$arch_dir/lib/liblitch_hint.a" "$arch_dir/lib/liblitch_max.a"
  archives+=("$merged")
done

output="$BUILT_PRODUCTS_DIR/liblitch_hint.a"
if [[ ${#archives[@]} -eq 1 ]]; then
  cp "${archives[0]}" "$output.tmp"
else
  xcrun lipo -create "${archives[@]}" -output "$output.tmp"
fi
mv -f "$output.tmp" "$output"
