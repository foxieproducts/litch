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
generator="Unix Makefiles"
# Some Apple Make versions miss source edits within the same second.
# Keep Ninja's cache separate so changing PATH cannot mix generators.
if [[ "$build_type" == Debug ]] && command -v ninja >/dev/null; then
  generator=Ninja
  build_root="$build_root/ninja"
fi
mkdir -p "$build_root" "$BUILT_PRODUCTS_DIR"
# Deterministic member dates let an unchanged Debug archive retain its
# timestamp, so Xcode need not relink Runner on the next incremental build.
libtool_flags=(-static)
if [[ "$build_type" == Debug ]]; then libtool_flags+=(-D); fi

# Apple Make compares whole seconds. If a changed input predates or
# shares a second with the last successful build, rebuild that slice.
# Normal edits still use Make's incremental graph. Never touch the sources.
build_debug_make_slice() {
  local dir="$1" root="$SRCROOT/../.." manifest="$1/debug-inputs"
  local clean= previous row file
  if [[ -e "$manifest.next" || ( ! -f "$manifest" && -f "$dir/lib/liblitch_hint.a" ) ]]; then
    clean=--clean-first
  fi
  find "$source_dir/CMakeLists.txt" "$source_dir/litch_hint.cpp" "$source_dir/include" \
    "$root/include" "$root/lib/litch-max/CMakeLists.txt" "$root/lib/litch-max/src" \
    "$root/lib/litch-max/include" "$root/lib/litch-max/vendor/mcu-max/src" \
    -type f -exec "$cmake_bin" -E sha256sum {} + | LC_ALL=C sort > "$manifest.next"
  if [[ -f "$manifest" ]] && ! cmp -s "$manifest" "$manifest.next"; then
    previous=$(stat -f %m "$manifest")
    LC_ALL=C comm -13 "$manifest" "$manifest.next" > "$manifest.changed"
    if [[ ! -s "$manifest.changed" ]]; then clean=--clean-first; fi
    while IFS= read -r row; do
      file=${row#*  }
      if [[ ! -f "$file" || $(stat -f %m "$file") -le $previous ]]; then
        clean=--clean-first
        break
      fi
    done < "$manifest.changed"
  fi
  "$cmake_bin" --build "$dir" --target litch_hint --parallel 1 ${clean:+"$clean"}
  touch "$manifest.next"
  mv -f "$manifest.next" "$manifest"
}

archives=()
for arch in $ARCHS; do
  case "$PLATFORM_NAME/$arch" in
    iphoneos/arm64|iphonesimulator/arm64|iphonesimulator/x86_64) ;;
    *) echo "error: Unsupported Litch target: $PLATFORM_NAME/$arch" >&2; exit 1 ;;
  esac
  arch_dir="$build_root/$arch"
  "$cmake_bin" -S "$source_dir" -B "$arch_dir" -G "$generator" \
    -DCMAKE_SYSTEM_NAME=iOS \
    -DCMAKE_OSX_SYSROOT="$sdk_path" \
    -DCMAKE_OSX_ARCHITECTURES="$arch" \
    -DCMAKE_OSX_DEPLOYMENT_TARGET="$IPHONEOS_DEPLOYMENT_TARGET" \
    -DCMAKE_BUILD_TYPE="$build_type" \
    -DCMAKE_ARCHIVE_OUTPUT_DIRECTORY="$arch_dir/lib" \
    -DLITCH_HINT_SHARED=OFF -DBUILD_TESTING=OFF
  if [[ "$build_type" == Debug && "$generator" == "Unix Makefiles" ]]; then
    build_debug_make_slice "$arch_dir"
  else
    "$cmake_bin" --build "$arch_dir" --target litch_hint --parallel 1
  fi

  # Static-library target dependencies are not folded into their parent archive.
  # Merge the two explicitly; never combine device and simulator slices.
  merged="$arch_dir/liblitch_hint_combined.a"
  xcrun --sdk "$PLATFORM_NAME" libtool "${libtool_flags[@]}" -o "$merged" \
    "$arch_dir/lib/liblitch_hint.a" "$arch_dir/lib/liblitch_max.a"
  archives+=("$merged")
done

output="$BUILT_PRODUCTS_DIR/liblitch_hint.a"
if [[ ${#archives[@]} -eq 1 ]]; then
  cp "${archives[0]}" "$output.tmp"
else
  xcrun lipo -create "${archives[@]}" -output "$output.tmp"
fi
if [[ "$build_type" == Debug && -f "$output" ]] && cmp -s "$output.tmp" "$output"; then
  rm -f "$output.tmp"
else
  mv -f "$output.tmp" "$output"
fi
