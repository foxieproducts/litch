import 'package:package_info_plus/package_info_plus.dart';

// Local candidate identity for owner review; build 56 follows the last source
// record only. Store build availability is unverified, so this is not reserved.
const AppReleaseIdentity litchAppReleaseIdentity = AppReleaseIdentity(
  version: '1.0.6',
  nativeVersion: '1.0.6',
  buildNumber: '56',
);

/// Human release identity is separate from native package version/build fields.
class AppReleaseIdentity {
  const AppReleaseIdentity({
    required this.version,
    required this.nativeVersion,
    required this.buildNumber,
  });

  final String version;
  final String nativeVersion;
  final String buildNumber;

  String versionFor(PackageInfo package) {
    if (version.isNotEmpty &&
        package.version == nativeVersion &&
        package.buildNumber == buildNumber) {
      return version;
    }
    // An overridden or legacy native package must not claim this release's N.
    return package.version.trim();
  }

  String compactVersionFor(PackageInfo package) {
    final String value = versionFor(package);
    final RegExpMatch? match = RegExp(r'^(\d+)\.(\d+)\.0$').firstMatch(value);
    return match == null ? value : '${match[1]}.${match[2]}';
  }
}
