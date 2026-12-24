# Foxie Litch for iOS and Android

The companion app connects to a physical Litch over Bluetooth. In **Play**, follow a live board game or open a saved game to replay its moves. **Litchcraft** lets you paint squares and create animations. You can edit artwork offline and send it when your board is connected. Use **Setup** to select a board, change settings or install firmware.

When connected to LITCH, the app can accelerate hint and computer move calculation. In Classic at Level 11, your phone can complete the same search budget faster. On its own, the board thinks for up to 11 seconds. Press **Hint** on Play or tap Circle on your board. A small phone icon beside a move means the board used your phone’s calculation. Litch-Max 1.1.0 uses a trained neural network (NNUE) for Classic chess. The board can also play on its own. [Phone engine and benchmarks](native/litch_hint/README.md) · [Board playing strength](../README.md#classic-cpu-difficulty)

To start over, choose **New game** in Play. On the board, hold X and Circle together at the same end for one second when they pulse green, or about two seconds during ordinary play.

In **Games**, open Game Review, select a move and choose **Play from here on Litch** to start a new board game from that position. You can also paste a Classic FEN. The app guides you through placement and keeps the original game in Games.

With firmware 1.0.6, you can open **Litchcraft** during a game. If pieces are on the board, choose **Use app only** to leave them in place and edit on your phone or tablet. To paint on the board, remove the pieces. An empty board opens your artwork without asking. Choose **Play** and follow the lights to put the pieces back. The same game resumes once the position settles.

During a firmware update, the app shows elapsed time and an estimate of the time remaining. If Bluetooth drops, keep the board powered on and the app open nearby. The app reconnects automatically and can resume from the last point the board verifies. If the update stops after repeated attempts, tap **Contact Support** to open a report.

## Help and privacy

Open **About → Litch Manual** for searchable, offline help with setup, the board controls, computer play, Duck chess, lighting and connection recovery. **Contact Support** opens an editable email draft. **About → Licenses** lists third-party software. The [app privacy policy](assets/privacy/foxie_litch_privacy_policy.md) is bundled in the app and links to the [Foxie Products privacy policy](https://foxieproducts.com/policies/privacy-policy).

## Building from source

The app uses Flutter 3.41.2. Install Xcode for iOS or the Android development tools for Android. From the repository root, run:

```sh
./litch doctor --scope flutter
./litch bootstrap flutter
./litch app build ios
./litch app build android
```

To run on a connected device, use `./litch app run ios` or `./litch app run android`. If several devices are connected, use `./litch app run --device <flutter-device-id>`. Use `./litch app analyze` for static analysis and `./litch app test -- test/owner_pairing_session_test.dart` to run a selected test.

For the complete app suite, prepare the [host test backends](../tools/qa/README.md#interactive-sync-backend-preparation) and run `./litch app test --all`. Local runs spread the longest journey across Flutter workers and check that the app-to-firmware and native phone-engine cases executed. Use `LITCH_DEV_FAST=0 ./litch app test --all` for unfiltered qualification.

The iOS and Android builds compile the connected move engine from the pinned
`lib/litch-max` submodule. Initialize submodules before building. iOS Runner
uses host CMake 3.20 or newer. Android Gradle uses SDK CMake 3.22.1 and the NDK
selected by the Flutter toolchain.

The [technical reference](../docs/spec/README.md) describes the board connection, firmware updates and settings. The app gets official firmware from the [release and beta catalogs](../docs/release/ci_foundation.md).

## Publishing the companion app

Build both store packages from the same clean release checkout of [foxieproducts/litch](https://github.com/foxieproducts/litch) on `main` or its approved release tag. From the repository root, confirm the source identity and install the pinned Flutter dependencies.

```sh
git status --short
git rev-parse HEAD
python3 tools/release/release_identity.py check --product app
cd app
flutter pub get --enforce-lockfile
```

After editing app or firmware release notes, refresh both offline Manual histories from the repository root:

```sh
python3 app/tool/sync_manual_release_history.py
```

Commit the generated `app/lib/src/models/manual_release_history_data.dart` with the source notes. The Manual history tests check parity.

The native version and build number come from [pubspec.yaml](pubspec.yaml). The app also records them in [AppReleaseIdentity](lib/src/models/app_release_identity.dart). To release a build you have already uploaded, select it in the store. For a changed binary, check the highest uploaded number in **both** stores, choose an unused higher number and commit the matching source values before packaging. Keep the source version and build number throughout export.

Use `release_identity.py prepare-app` to set the app version and build independently. Record the full Git commit from the packaging step with each submission. When a store confirms its production release or rollout has started, tag that platform using the version and build displayed by the store. Each store can go live on its own date.

```sh
python3 tools/release/tag_published_app.py ios --version "$store_version" --build "$store_build" --source "$build_commit"
python3 tools/release/tag_published_app.py android --version "$store_version" --build "$store_build" --source "$build_commit"
```

Run the matching command from the repository root for each published platform. It checks the package identity at the build commit, creates `app-ios-<version>-build-<number>` or `app-android-<version>-build-<number>` on origin and verifies the remote tag. A retry accepts the same commit. An existing tag at a different commit requires reconciliation with the shipped package.

Before packaging, enter the native version, build number and concise release notes in [the app release catalog](assets/releases/app_store_notes.json). Use that text for both store submissions. The English notes for 1.0.2 (51) match both App Store Connect and Play Console. If the stores use different copy, record each difference in `platform_notes`. Run `test/app_release_identity_test.dart` to check that the prepared build has notes. The app can then show the exact release text offline.

Android uses the package installation and update times to recognize an upgrade. iOS records the observed native build in Application Support and excludes that identity from backups. Builds newer than stock 1.0.2 (51) capture its startup evidence in `AppDelegate.init`, before `super.init` creates Flutter's callback cache and before Dart writes new traces. This also covers upgrades that skip 1.0.3. A bounded, valid stock launch record or console snapshot identifies a previously used container; the existing backup-excluded `Library/Caches/flutter_callback_cache.json` additionally identifies retained local Flutter state. A populated stock container still qualifies if its cache was evicted or its data was restored. The notes are marked seen only after they appear, and the independent app-notice opt-out remains in effect.

A clean install or delete/redownload stays quiet, regardless of earlier Apple purchase history. Stock 1.0.2 that was never launched, or whose startup evidence is absent or invalid, has no reliable prior-use signal and establishes a silent baseline. The migration also writes a separate backed-up app-generation marker; a restored modern container without its excluded identity establishes a baseline rather than repeating the stock migration. Modern trace records carry that generation too, guarding against reclassification after failed marker writes. Neither account-wide StoreKit history nor filesystem dates are used to infer an update. Storage/metadata failures do not interrupt startup; they may prevent a notice. Later upgrades compare the observed native build normally.

### Google Play

The release build has been verified with JDK 21 and Android SDK 36. Use `flutter doctor -v` to check the JDK Flutter selected. Use the existing Foxie Play upload key for `com.foxieproducts.litch_mobile`. On the signing machine, supply an ignored `android/key.properties` with `storeFile`, `storePassword`, `keyAlias` and `keyPassword`. The keystore path can be absolute or relative to `app/android/`. Keep the keystore outside the checkout and restrict access to the properties file.

From `app/`, explicitly request the store signing configuration. A plain local release build uses the QA key. For the manifest check, set `BUNDLETOOL_JAR` to your [bundletool JAR](https://developer.android.com/tools/bundletool).

```sh
ORG_GRADLE_PROJECT_storeSigning=true flutter build appbundle --release --no-pub
aab=build/app/outputs/bundle/release/app-release.aab
jarsigner -verify "$aab"
keytool -printcert -jarfile "$aab"
java -jar "$BUNDLETOOL_JAR" dump manifest --bundle="$aab" --module=base
```

Match the SHA-256 fingerprint to **Upload key certificate** in Play Console's **App integrity** page. Check the package, version name and version code in the bundle manifest. For an authorized delivery, open the existing Foxie Litch app in Play Console, select the intended track, create a draft release and upload this AAB. Confirm the parsed version and review the device coverage before sending changes for review or starting a rollout. Google Play signs the APKs it delivers to users. [Google's release guide](https://support.google.com/googleplay/android-developer/answer/9859348?hl=en)

### App Store Connect

Build the next store archive with the iOS 27 SDK or later. Runner and CocoaPods target iOS 15.0. Apple requires SDK 27 and a deployment target of at least 15.0 for uploads starting in April 2027. Xcode 27.2 includes SDK 27.2 and requires macOS Tahoe 26.6 or later. [Apple submission requirements](https://developer.apple.com/app-store/submitting/) · [Xcode 27.2 release notes](https://developer.apple.com/documentation/xcode-release-notes/xcode-27_2-release-notes)

After upgrading macOS and installing the release of Xcode, confirm the selected tools before preparing the archive.

```sh
sw_vers -productVersion
xcode-select -p
xcodebuild -version
xcrun --sdk iphoneos --show-sdk-version
```

With CocoaPods and access to the **Foxie Products, LLC** Apple Developer team, configure Flutter and open its workspace from `app/`. Runner checks the selected device SDK and deployment target during Archive.

```sh
flutter build ios --release --config-only --no-codesign --no-pub
open ios/Runner.xcworkspace
```

In Xcode, choose the **Runner** scheme and a generic iOS device, then **Product → Archive**. In Organizer check that the archive shows `com.foxieproducts.litchMobile`, the Foxie team, and the source version and build number. Before distributing, inspect the fresh archive. Set `ARCHIVE_PATH` to its path. Confirm `DTSDKName` reports `iphoneos27` or later, `MinimumOSVersion` is `15.0`, and the launch storyboard named in the app’s plist exists in its bundle. [Apple launch screen validation](https://developer.apple.com/documentation/technotes/tn3208-preparing-your-apps-launch-screen-to-meet-app-store-requirements)

```sh
runner="$ARCHIVE_PATH/Products/Applications/Runner.app"
plutil -extract DTSDKName raw "$runner/Info.plist"
plutil -extract MinimumOSVersion raw "$runner/Info.plist"
launch=$(plutil -extract UILaunchStoryboardName raw "$runner/Info.plist")
find "$runner" -type d -name "$launch.storyboardc" -print
xcrun vtool -show-build "$runner/Runner"
ios/scripts/verify_litch_hint_exports.sh "$ARCHIVE_PATH"
```

Use Organizer’s **Validate App** on the intended archive. For an authorized upload, use **Distribute App → Custom → App Store Connect → Upload**. Turn off **Manage version and build number** and leave **TestFlight internal testing only** off so the build remains eligible for the App Store. Use the team's authorized signing method. Organizer supports Apple's cloud-managed distribution certificate. Automatic signing can create or update provisioning profiles, App IDs and certificates.

For App Store review starting in April 2027, include iPhone Duo screenshots when the archive uses SDK 27.1 or later. [Apple screenshot specifications](https://developer.apple.com/help/app-store-connect/reference/app-information/screenshot-specifications/)

For an inspection-only IPA, choose **Export** in the same Organizer flow. A Mac with the matching local distribution signing identity and profile can also export an existing archive from `app/` with the checked-in [export settings](ios/AppStoreExportOptions.plist). Set `ARCHIVE_PATH` to the signed `.xcarchive`. If command-line export reports a missing distribution certificate and the team uses cloud signing, use Organizer with the authorized Apple account.

```sh
ios/scripts/export_verified_ipa.sh "$ARCHIVE_PATH" build/ios/store-export
```

Before delivery, verify the distribution signature and embedded profile, and check that every embedded executable targets physical iOS. An arm64 simulator binary also reports arm64, so inspect its platform with `xcrun vtool -show-build`. After Apple processes the upload, select that build on the intended App Store version. Submitting the version for review and releasing it are separate store actions. [Apple's distribution guide](https://developer.apple.com/documentation/xcode/distributing-your-app-for-beta-testing-and-releases)
