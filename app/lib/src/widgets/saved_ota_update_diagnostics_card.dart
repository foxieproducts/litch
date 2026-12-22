import 'package:flutter/material.dart';

import '../services/ota/ota_update_diagnostics_store.dart';
import 'ota_update_diagnostics_card.dart';

/// Reads local update diagnostics without opening a board connection.
class SavedOtaUpdateDiagnosticsCard extends StatefulWidget {
  const SavedOtaUpdateDiagnosticsCard({super.key, this.reading});

  final Future<OtaDiagnosticsReadResult?>? reading;

  @override
  State<SavedOtaUpdateDiagnosticsCard> createState() =>
      _SavedOtaUpdateDiagnosticsCardState();
}

class _SavedOtaUpdateDiagnosticsCardState
    extends State<SavedOtaUpdateDiagnosticsCard> {
  late final Future<OtaDiagnosticsReadResult?> _offlineReading = _load();

  Future<OtaDiagnosticsReadResult?> _load() async {
    try {
      return await (await OtaUpdateDiagnosticsStore.open()).load();
    } catch (_) {
      return null;
    }
  }

  @override
  Widget build(BuildContext context) {
    return FutureBuilder<OtaDiagnosticsReadResult?>(
      future: widget.reading ?? _offlineReading,
      builder: (context, snapshot) {
        final result = snapshot.data;
        if (result == null ||
            result.availability == OtaDiagnosticsAvailability.empty) {
          return const SizedBox.shrink();
        }
        return OtaUpdateDiagnosticsCard(result: result);
      },
    );
  }
}
