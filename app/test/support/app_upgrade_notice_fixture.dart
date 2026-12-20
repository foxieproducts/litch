import 'package:litch_mobile/src/services/app_upgrade_notice_service.dart';
import 'package:package_info_plus/package_info_plus.dart';

/// Supplies the OS package metadata and per-install identity used at launch.
AppUpgradeNoticeService firstInstallNoticeService() {
  final installed = DateTime.utc(2026, 1, 1);
  String? identity;
  return AppUpgradeNoticeService(
    loadPackageInfo: () async => PackageInfo(
      appName: 'Foxie Litch',
      packageName: 'com.foxieproducts.litchMobile',
      version: '1.0.6',
      buildNumber: '56',
      installTime: installed,
      updateTime: installed,
    ),
    readIdentity: () async => identity,
    writeIdentity: (value) async {
      identity = value;
      return true;
    },
  );
}
