# Native application packaging

Both applications build the local `litch_hint` CMake target and the pinned
`lib/litch-max` submodule from source. The platform wrappers do not select a
different search profile. Initialize the engine submodule before building.

## iOS

Runner's **Build Litch Native Engine** phase runs
`ios/scripts/build_litch_hint.sh`. CMake 3.20 or newer must be installed on the
build host; `LITCH_HINT_CMAKE` can name its executable when it is not on `PATH`
or in the standard Homebrew locations. The script never installs tools.

The build uses Xcode's selected SDK, architecture list, deployment target, and
configuration. Debug maps to CMake Debug; Release and Profile map to Release.
Device arm64 and simulator arm64/x86_64 are supported. Separate CMake caches
live beneath `DERIVED_FILE_DIR`; generated archives live in Xcode build
directories. Device and simulator slices are never mixed in a fat archive.
There is no checked-in binary or separately signed framework.

For Debug builds, put Ninja on Xcode's `PATH` to use its high-resolution
dependency tracking. The script keeps the Ninja cache separate from the
Unix Makefiles fallback. With Apple Make, a changed input from the same
second as the previous build or earlier triggers a clean build of the slice.
Debug archives use deterministic member dates. When their contents match,
the script preserves the existing product and its modification time.
Release and Profile continue to use Unix Makefiles and the original merge.

Because a CMake static library does not contain its static dependencies, the
script combines `liblitch_hint.a` and `liblitch_max.a` before linking Runner.
`Flutter/LitchHint.xcconfig` retains the eight C ABI functions during dead
stripping and links Apple's libc++. Dart resolves them with
`DynamicLibrary.process()`. Add an explicit linker root there if the public
C ABI gains another entry point. CMake compilation is serial by default.

## Android

The app's existing Gradle build uses `externalNativeBuild` with CMake 3.22.1,
the Flutter-selected NDK, `LITCH_HINT_SHARED=ON`, and `ANDROID_STL=c++_shared`.
The Android SDK must contain that CMake version and the selected NDK. Flutter
continues to choose the packaged ABIs; no extra ABI filter is imposed here.
The Android Gradle plugin packages `liblitch_hint.so` and its shared C++ runtime.
Dart opens `liblitch_hint.so` by name. No JNI or Kotlin bridge is required.

## Release validation

The shared Runner scheme checks all eight dynamic C ABI exports in the final
installed executable as a required archive target. The local IPA export command
in the app README checks the archive and every exported IPA. To inspect an
Organizer export or a simulator build, pass its `.ipa` or `Runner.app` to
`ios/scripts/verify_litch_hint_exports.sh`. Exercise the Dart loader in a
simulator or physical release app before release. For Android, inspect every
requested ABI in the APK/AAB, verify the C ABI exports and `libc++_shared.so`
dependency, and check ELF load-segment and package alignment for 16 KiB pages.
These build checks do not measure phone latency, energy, or engine strength.

Flutter 3.41 also supports native-asset build hooks. This integration uses the
existing Xcode/Gradle builds so both platforms share the existing CMake policy
without adding a second toolchain package or a generated binary distribution.
