# Verifying the dependency inventory and notices

Run `./litch release check` from the repository root to regenerate and compare
the dependency inventory, software bill of materials and both notice files.
The check runs offline. It uses the [license source index](../../tools/release/dependency_license_evidence.json)
and the license texts and package metadata included in the repository.

## Refresh the Android release classpath

When a Gradle or Pub input changes, capture the resolved Android release dependencies again. Use the Flutter SDK pinned in `app/pubspec.yaml`, the Gradle version specified by the wrapper, and a populated local dependency cache. The ignored `app/android/local.properties` supplies `flutter.sdk` and `sdk.dir`. Run these commands from the repository root with that Gradle distribution on your path. [Gradle wrapper configuration](../../app/android/gradle/wrapper/gradle-wrapper.properties)

```sh
capture_dir=$(mktemp -d)
(cd app && flutter pub get --offline --enforce-lockfile)
(cd app/android && gradle --offline -I ../../tools/release/capture_android_runtime.init.gradle \
  "-PandroidRuntimeInventoryOutput=$capture_dir/android_runtime_inventory.json" \
  :app:captureReleaseRuntimeInventory)
diff -u tools/release/android_runtime_inventory.json "$capture_dir/android_runtime_inventory.json"
```

Review the module coordinates, dependency graph and artifact hashes along with the input hashes. If a dependency changed, update its license evidence. Once reviewed, copy the capture to `tools/release/android_runtime_inventory.json`, run `python3 tools/release/release_inventory.py`, then run `./litch release check`.

The companion engine's reviewed notice lives beside its native build. The generator includes it in the mobile supplement and labels the trained-network attribution for both the board and the app. [Companion engine notice](../../app/native/litch_hint/NOTICE)

See the [release guide](README.md) for the files distributed with Litch.
