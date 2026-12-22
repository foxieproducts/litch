import 'package:flutter/material.dart';

import '../localization/litch_strings.dart';
import '../models/firmware_provenance.dart';

class FirmwareProvenanceCard extends StatelessWidget {
  const FirmwareProvenanceCard({
    super.key,
    required this.provenance,
    this.installedVersion,
  });

  final FirmwareProvenance provenance;
  final String? installedVersion;

  @override
  Widget build(BuildContext context) {
    final strings = litchStrings(context);
    final (icon, color, title, message) = provenance.isOfficial
        ? (
            Icons.verified_outlined,
            Colors.green,
            strings.provenanceOfficialTitle,
            strings.provenanceOfficialHelp,
          )
        : switch (provenance.state) {
            FirmwareProvenanceState.custom => (
              Icons.build_outlined,
              Colors.blue,
              strings.provenanceCustomTitle,
              strings.provenanceCustomHelp,
            ),
            FirmwareProvenanceState.offline => (
              Icons.bluetooth_disabled_outlined,
              Colors.grey,
              strings.provenanceOfflineTitle,
              strings.provenanceOfflineHelp,
            ),
            _ => (
              Icons.help_outline,
              Colors.orange,
              strings.provenanceUnverifiedTitle,
              installedVersion?.trim().isNotEmpty == true
                  ? strings.provenanceUnverifiedVersionHelp(installedVersion!)
                  : strings.provenanceUnverifiedHelp,
            ),
          };
    return Card(
      child: Padding(
        padding: const EdgeInsets.all(16),
        child: Row(
          crossAxisAlignment: CrossAxisAlignment.start,
          children: <Widget>[
            Icon(icon, color: color),
            const SizedBox(width: 12),
            Expanded(
              child: Column(
                crossAxisAlignment: CrossAxisAlignment.start,
                children: <Widget>[
                  Text(title, style: Theme.of(context).textTheme.titleMedium),
                  const SizedBox(height: 4),
                  Text(message),
                ],
              ),
            ),
          ],
        ),
      ),
    );
  }
}
