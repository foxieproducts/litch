import 'package:package_info_plus/package_info_plus.dart';

// Prepared local release identity. Build 57 follows the prior listed app build;
// store availability is unverified, so it has not been reserved or uploaded.
const AppReleaseIdentity litchAppReleaseIdentity = AppReleaseIdentity(
  version: '1.0.7',
  nativeVersion: '1.0.7',
  buildNumber: '57',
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
