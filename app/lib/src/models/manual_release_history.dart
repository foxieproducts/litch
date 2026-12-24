import 'manual_release_history_data.dart';

export 'manual_release_history_data.dart' show ManualReleaseEntry;

/// Offline Manual entries generated from the release sources.
abstract final class ManualReleaseHistory {
  static const apps = manualAppHistory;
  static const firmware = manualFirmwareHistory;

  static String searchText(List<ManualReleaseEntry> entries) => entries
      .map(
        (entry) =>
            '${entry.version}\n${entry.build ?? ''}\n${entry.lines.join('\n')}',
      )
      .join('\n\n');
}
