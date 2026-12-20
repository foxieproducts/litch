import 'dart:async';

import 'package:flutter/material.dart';
import 'package:flutter_reactive_ble/flutter_reactive_ble.dart';
import 'package:flutter/services.dart';
import 'package:intl/intl.dart';
import 'package:package_info_plus/package_info_plus.dart';
import 'package:shared_preferences/shared_preferences.dart';

import '../../l10n/generated/app_localizations.dart';
import '../constants/firmware_release.dart';
import '../localization/litch_strings.dart';
import '../localization/presentation_strings.dart';
import '../models/app_release_identity.dart';
import '../models/firmware_provenance.dart';
import '../models/firmware_release_snapshot.dart';
import '../models/litch_device_capabilities.dart';
import '../services/firmware_artifact_validator.dart';
import '../services/firmware_download_service.dart';
import '../services/firmware_preference_fallback.dart';
import '../services/firmware_status_text.dart';
import '../services/firmware_transfer_estimate.dart';
import '../services/litch_ble_service.dart';
import '../services/ota/litch_firmware_uploader.dart';
import '../services/ota/ota_benchmark_runner.dart';
import '../services/ota/ota_post_reboot_verifier.dart';
import '../widgets/firmware_provenance_card.dart';
import '../widgets/firmware_release_notes_card.dart';
import '../widgets/firmware_update_card.dart';
import '../widgets/litch_workspace_geometry.dart';
import '../widgets/reading_pane.dart';
import 'support_report_screen.dart';

export '../models/firmware_release_snapshot.dart'
    show FirmwareUpdateAvailability;

class FirmwareScreen extends StatefulWidget {
  const FirmwareScreen({
    super.key,
    required this.bleService,
    required this.boardId,
    required this.onRequestShowFirmwareTab,
    required this.onUpdateActivityChanged,
    this.onAvailabilityChanged,
    this.transferElapsed,
    this.benchmarkProgress,
    FirmwareDownloadService? downloadService,
  }) : _downloadService = downloadService;

  final FirmwareDownloadService? _downloadService;

  /// Monotonic presentation clock; injectable for deterministic progress tests.
  @visibleForTesting
  final Duration Function()? transferElapsed;

  final LitchBleService bleService;
  final String boardId;
  final VoidCallback onRequestShowFirmwareTab;
  final ValueChanged<bool> onUpdateActivityChanged;
  final ValueChanged<FirmwareUpdateAvailability>? onAvailabilityChanged;
  final OtaBenchmarkProgress? benchmarkProgress;

  @override
  State<FirmwareScreen> createState() => _FirmwareScreenState();
}

class _FirmwareScreenState extends State<FirmwareScreen>
    with WidgetsBindingObserver {
  static const String allowBetaUpdatesKey = 'allow_beta_updates';
  static const FirmwarePreferenceFallback _fallbackPreferences =
      FirmwarePreferenceFallback();
  late final FirmwareDownloadService _downloadService =
      widget._downloadService ?? FirmwareDownloadService();

  bool _useBetaFirmware = false;
  bool _loadingVersion = false;
  bool _releaseLoadFailed = false;
  bool _downloadingFirmware = false;
  bool _uploadingFirmware = false;
  bool _uploadFlowActive = false;
  bool _verifyingFirmware = false;
  bool _restoringOtaVerification = true;
  StreamSubscription<ConnectionStateUpdate>? _connectionSub;
  StreamSubscription<bool>? _readinessSub;
  bool _hasVerificationStatus = false;
  String? _terminalUploadFailureBoardId;
  bool _showSupportAfterExhaustion = false;
  bool get _canReplaceRoutineStatus =>
      !_hasVerificationStatus && _terminalUploadFailureBoardId == null;
  String _versionDetails = '';
  String Function(AppLocalizations) _status = (strings) =>
      strings.updateInfoAuto;
  double _downloadProgress = 0;
  double _uploadProgress = 0;
  bool _retryStatusVisible = false;
  bool _transferringFirmware = false;
  bool _transferClockStarted = false;
  Duration? _transferElapsedOrigin;
  final _transferEstimate = FirmwareTransferEstimate();
  final _transferClock = Stopwatch();
  Timer? _transferUiTick;
  final _transferDisplayKey = GlobalKey();
  bool _transferRevealAttempted = false;
  int _transferRevealEpoch = 0;
  int _activeTouchCount = 0;

  void _trackTransferPointer() {
    _activeTouchCount += 1;
    if (_uploadFlowActive || widget.benchmarkProgress?.isRunning == true) {
      // A gesture during activity owns the viewport, even before bytes
      // arrive. It also retires a queued reveal before its next layout frame.
      _transferRevealAttempted = true;
      _transferRevealEpoch += 1;
    }
  }

  void _releaseTransferPointer() {
    if (_activeTouchCount > 0) _activeTouchCount -= 1;
  }

  void _revealTransferOnce() {
    if (_transferRevealAttempted) return;
    _transferRevealAttempted = true;
    final attempt = _transferRevealEpoch;
    WidgetsBinding.instance.addPostFrameCallback((_) {
      if (!mounted ||
          (!_transferringFirmware &&
              widget.benchmarkProgress?.isRunning != true) ||
          attempt != _transferRevealEpoch ||
          _activeTouchCount != 0) {
        return;
      }
      final context = _transferDisplayKey.currentContext;
      if (context == null) return;
      final scrollable = Scrollable.maybeOf(context);
      final box = context.findRenderObject();
      final viewport = scrollable?.context.findRenderObject();
      if (scrollable == null ||
          box is! RenderBox ||
          viewport is! RenderBox ||
          scrollable.position.isScrollingNotifier.value) {
        return;
      }
      final content = box.localToGlobal(Offset.zero) & box.size;
      final bounds = viewport.localToGlobal(Offset.zero) & viewport.size;
      if (content.left >= bounds.left &&
          content.right <= bounds.right &&
          content.top >= bounds.top &&
          content.bottom <= bounds.bottom) {
        return;
      }
      // One layout-owned reveal after entry, never per-progress scrolling or
      // a focus request. An active user gesture always wins this opportunity.
      unawaited(scrollable.position.ensureVisible(box, alignment: 0));
    });
  }

  Duration get _transferElapsed {
    final injected = widget.transferElapsed?.call();
    if (injected == null) return _transferClock.elapsed;
    if (!_transferClockStarted) return Duration.zero;
    final origin = _transferElapsedOrigin ?? injected;
    return injected < origin ? Duration.zero : injected - origin;
  }

  void _resetTransferPresentation() {
    _transferringFirmware = false;
    _transferClockStarted = false;
    _transferElapsedOrigin = null;
    _transferClock
      ..stop()
      ..reset();
    _transferEstimate.reset();
    _transferUiTick?.cancel();
    _transferUiTick = null;
  }

  void _recordTransferProgress(double progress) {
    _transferEstimate.add(progress, _transferElapsed);
    if (!_transferringFirmware) {
      _transferUiTick?.cancel();
      _transferUiTick = null;
      return;
    }
    _revealTransferOnce();
    // Only the active byte-transfer surface refreshes once a second. This
    // expires a stalled estimate even when no progress callback arrives.
    _transferUiTick ??= Timer.periodic(const Duration(seconds: 1), (_) {
      if (mounted) setState(() {});
    });
  }

  void _acceptTransferStart(double confirmedProgress) {
    if (!mounted || !_uploadFlowActive) return;
    setState(() {
      if (!_transferClockStarted) {
        _transferElapsedOrigin = widget.transferElapsed?.call();
        _transferClock
          ..reset()
          ..start();
        _transferClockStarted = true;
      }
      _transferEstimate.reset();
      _transferringFirmware = true;
      _retryStatusVisible = false;
      final progress = confirmedProgress.clamp(0.0, .99).toDouble();
      _uploadProgress = progress;
      _recordTransferProgress(confirmedProgress);
    });
  }

  String? _websiteVersion;
  String? _boardVersion;
  String? _versionBoardId;
  int? _versionConnectionToken;
  String? _capabilitiesBoardId;
  int? _capabilitiesConnectionToken;
  bool _preferencesAvailable = true;
  bool _preferencesLoaded = false;
  Future<void>? _connectedBoardRefresh;
  String? _connectedBoardRefreshProbe;
  String? _appVersion;
  FirmwareReleaseSnapshot? _releaseSnapshot;
  int _releaseLoadGeneration = 0;
  FirmwareProvenance _provenance = FirmwareProvenance.offline;
  Future<void>? _provenanceRefreshFuture;
  Timer? _provenanceRetry;
  int _provenanceRefreshEpoch = 0;
  int _provenanceReadEpoch = -1;
  int _provenanceRetriesRemaining = 0;
  bool _provenanceRefreshQueued = false;
  bool _provenanceVisible = false;
  bool _foreground = true;
  LitchDeviceCapabilities? _capabilities;
  OtaVerificationTarget? get _pendingOtaVerification =>
      widget.bleService.pendingOtaVerification;
  bool get _isUpdateModal =>
      _uploadFlowActive ||
      _uploadingFirmware ||
      _downloadingFirmware ||
      _verifyingFirmware ||
      widget.benchmarkProgress?.isRunning == true;

  String get _targetBoardId => widget.bleService.connectedId ?? widget.boardId;

  bool get _supportsUpdate =>
      widget.bleService.isConnected &&
      (_capabilities?.supportsFirmwareUpdate ?? false);

  String? get _currentInstalledVersion =>
      !_isUpdateModal &&
          _pendingOtaVerification == null &&
          _versionBoardId != null &&
          _versionConnectionToken != null &&
          _isCurrentBoardRead(_versionBoardId!, _versionConnectionToken!)
      ? _boardVersion
      : null;

  String? _updateGuidance(AppLocalizations strings) {
    if (_isUpdateModal || _pendingOtaVerification != null) return null;
    if (!widget.bleService.isConnected) return strings.connectBeforeUpdate;
    final capabilities = _capabilities;
    if (capabilities == null || capabilities.supportsFirmwareUpdate) {
      return null;
    }
    if (!capabilities.explicitlyReported) return strings.boardRefreshFailed;
    return strings.manualUsbUpdate(capabilities.hardwareLabel);
  }

  FirmwareReleaseInfo get _selectedRelease =>
      _useBetaFirmware ? FirmwareReleaseInfo.beta : FirmwareReleaseInfo.stable;

  String _releaseLabel(AppLocalizations strings) =>
      _selectedRelease.channel == FirmwareReleaseChannel.beta
      ? strings.betaFirmware.toLowerCase()
      : strings.stableFirmware.toLowerCase();

  @override
  void initState() {
    super.initState();
    final lifecycle = WidgetsBinding.instance.lifecycleState;
    _foreground = lifecycle == null || lifecycle == AppLifecycleState.resumed;
    WidgetsBinding.instance.addObserver(this);
    _connectionSub = widget.bleService.connectionStream.listen(
      _onConnectionChanged,
    );
    if (widget.benchmarkProgress?.isRunning == true) _revealTransferOnce();
    _readinessSub = widget.bleService.productReadinessStream.listen((ready) {
      if (ready && !_isUpdateModal && _pendingOtaVerification == null) {
        unawaited(_refreshConnectedBoard());
      }
    });
    _initializeScreen();
  }

  @override
  void didChangeDependencies() {
    super.didChangeDependencies();
    final visible = TickerMode.valuesOf(context).enabled;
    if (visible == _provenanceVisible) return;
    _provenanceVisible = visible;
    _restartProvenanceRefresh();
  }

  @override
  void didUpdateWidget(covariant FirmwareScreen oldWidget) {
    super.didUpdateWidget(oldWidget);
    if (_terminalUploadFailureBoardId != null &&
        ((oldWidget.boardId != widget.boardId &&
                widget.boardId != _terminalUploadFailureBoardId) ||
            (oldWidget.bleService != widget.bleService &&
                _targetBoardId != _terminalUploadFailureBoardId))) {
      _terminalUploadFailureBoardId = null;
      _showSupportAfterExhaustion = false;
      _status = (strings) => strings.updateInfoAuto;
    }
    if (oldWidget.bleService != widget.bleService ||
        oldWidget.boardId != widget.boardId) {
      unawaited(_connectionSub?.cancel());
      _connectionSub = widget.bleService.connectionStream.listen(
        _onConnectionChanged,
      );
      unawaited(_readinessSub?.cancel());
      _readinessSub = widget.bleService.productReadinessStream.listen((ready) {
        if (ready && !_isUpdateModal && _pendingOtaVerification == null) {
          unawaited(_refreshConnectedBoard());
        }
      });
      ++_releaseLoadGeneration;
      _releaseSnapshot = null;
      _capabilities = null;
      _boardVersion = null;
      _versionBoardId = null;
      _capabilitiesBoardId = null;
      _hasVerificationStatus = false;
      _connectedBoardRefresh = null;
      _connectedBoardRefreshProbe = null;
      unawaited(_refreshConnectedBoard());
      _restartProvenanceRefresh();
    }
    if (oldWidget.benchmarkProgress?.isRunning != true &&
        widget.benchmarkProgress?.isRunning == true) {
      _cancelProvenanceRefresh();
      _transferRevealEpoch += 1;
      _transferRevealAttempted = false;
      _revealTransferOnce();
    }
  }

  @override
  void didChangeAppLifecycleState(AppLifecycleState state) {
    _foreground = state == AppLifecycleState.resumed;
    _restartProvenanceRefresh();
    if (_foreground && !_isUpdateModal && _pendingOtaVerification == null) {
      unawaited(_loadVersionDetails());
    }
    if (state == AppLifecycleState.resumed && _transferringFirmware) {
      // Background time cannot lend confidence to a newly visible estimate.
      setState(_transferEstimate.reset);
    }
  }

  void _onConnectionChanged(ConnectionStateUpdate update) {
    if (update.connectionState == DeviceConnectionState.disconnected) {
      _cancelProvenanceRefresh();
      if (_transferringFirmware && !_uploadFlowActive) {
        setState(_resetTransferPresentation);
      }
      if (!widget.bleService.isConnected && !_isUpdateModal) {
        setState(() {
          _provenance = FirmwareProvenance.offline;
          _capabilities = null;
          if (!_hasVerificationStatus) _boardVersion = null;
        });
        _notifyAvailability();
      }
    }
    if (update.connectionState == DeviceConnectionState.connected) {
      if (_terminalUploadFailureBoardId != null &&
          update.deviceId != _terminalUploadFailureBoardId) {
        setState(() {
          _terminalUploadFailureBoardId = null;
          _showSupportAfterExhaustion = false;
          _status = (strings) => strings.updateInfoAuto;
        });
      }
      _cancelProvenanceRefresh();
      if (_pendingOtaVerification != null) {
        unawaited(_verifyPendingUpdate());
      } else if (!_isUpdateModal) {
        unawaited(_refreshConnectedBoard());
      }
    }
  }

  bool _isCurrentBoardRead(String boardId, int connectionToken) =>
      mounted &&
      widget.bleService.isConnected &&
      widget.bleService.connectedId == boardId &&
      _targetBoardId == boardId &&
      widget.bleService.connectionSessionToken == connectionToken;

  Future<void> _refreshConnectedBoard() {
    if (!_preferencesLoaded || !widget.bleService.productReady) {
      return Future<void>.value();
    }
    final probe = '$_targetBoardId:${widget.bleService.connectionSessionToken}';
    final pending = _connectedBoardRefresh;
    if (pending != null && _connectedBoardRefreshProbe == probe) return pending;
    _connectedBoardRefreshProbe = probe;
    final refresh = _readConnectedBoard();
    _connectedBoardRefresh = refresh;
    return refresh.whenComplete(() {
      if (identical(_connectedBoardRefresh, refresh)) {
        _connectedBoardRefresh = null;
      }
    });
  }

  Future<void> _readConnectedBoard() async {
    final service = widget.bleService;
    final boardId = _targetBoardId;
    final connectionToken = widget.bleService.connectionSessionToken;
    await _refreshCapabilities(refresh: true);
    if (!identical(service, widget.bleService) ||
        !_isCurrentBoardRead(boardId, connectionToken) ||
        _isUpdateModal) {
      return;
    }
    await Future.wait(<Future<void>>[
      _loadVersionDetails(),
      _refreshProvenance(),
    ]);
  }

  @override
  void dispose() {
    WidgetsBinding.instance.removeObserver(this);
    _cancelProvenanceRefresh();
    _resetTransferPresentation();
    _transferClock.stop();
    unawaited(_connectionSub?.cancel());
    unawaited(_readinessSub?.cancel());
    _downloadService.dispose();
    super.dispose();
  }

  Future<void> _initializeScreen() async {
    try {
      await widget.bleService.restorePendingOtaVerification();
    } catch (_) {
      if (mounted) {
        setState(() {
          _restoringOtaVerification = false;
          _hasVerificationStatus = true;
          _status = (strings) => localizedVerification(
            strings,
            const OtaPostRebootPending(
              'The saved update could not be read. Restart the app and retry. '
              'If this continues, open Help and send a support report.',
            ),
          );
        });
      }
      return;
    }
    if (!mounted) return;
    setState(() => _restoringOtaVerification = false);
    if (_pendingOtaVerification == null) {
      // Visible provenance does not wait for optional phone metadata.
      // Hidden pages prewarm version/capabilities only; pending updates retain
      // their independent verification owner.
      unawaited(_refreshProvenance());
    }
    await _loadAppVersion();
    await _loadPersistedPreferences();
    if (!mounted) {
      return;
    }
    _preferencesLoaded = true;
    if (_pendingOtaVerification != null) {
      await _verifyPendingUpdate();
      return;
    }
    final failed = widget.bleService.failedOtaVerification;
    if (failed != null && failed.target.deviceId == _targetBoardId) {
      _hasVerificationStatus = true;
      _boardVersion = failed.result.version;
      _status = (strings) => localizedVerification(strings, failed.result);
    }
    await _refreshCapabilities();
    if (!mounted) return;
    await _loadVersionDetails();
  }

  Future<void> _refreshCapabilities({bool refresh = false}) async {
    final service = widget.bleService;
    final readyAtStart = service.productReady;
    final boardId = _targetBoardId;
    final connectionToken = widget.bleService.connectionSessionToken;
    final LitchDeviceCapabilities capabilities = await widget.bleService
        .fetchDeviceCapabilities(deviceId: boardId, refresh: refresh);
    if (!identical(service, widget.bleService) ||
        (!readyAtStart && service.productReady) ||
        !_isCurrentBoardRead(boardId, connectionToken)) {
      return;
    }
    setState(() {
      _capabilities = capabilities;
      _capabilitiesBoardId = boardId;
      _capabilitiesConnectionToken = connectionToken;
    });
    _notifyAvailability();
  }

  Future<void> _loadAppVersion() async {
    String? label;
    try {
      final PackageInfo packageInfo = await PackageInfo.fromPlatform();
      final String version = litchAppReleaseIdentity.compactVersionFor(
        packageInfo,
      );
      if (version.isNotEmpty) label = version;
    } catch (_) {}

    if (!mounted) {
      return;
    }

    setState(() {
      _appVersion = label;
    });
  }

  Future<void> _loadVersionDetails() async {
    final FirmwareReleaseInfo release = _selectedRelease;
    final int generation = ++_releaseLoadGeneration;

    setState(() {
      _loadingVersion = true;
      _releaseLoadFailed = false;
      _releaseSnapshot = null;
      if (_canReplaceRoutineStatus) {
        _status = (strings) => strings.loadingUpdateDetails;
      }
    });
    _notifyAvailability();
    // Installed identity remains readable over BLE when optional release
    // metadata is offline or unavailable.
    final installedRead = !_hasVerificationStatus
        ? _refreshBoardVersion()
        : Future<void>.value();

    try {
      final FirmwareReleaseSnapshot snapshot = await _downloadService
          .fetchReleaseSnapshot(release);
      final String markdown = snapshot.notesMarkdown;
      if (!_isCurrentReleaseLoad(release, generation)) {
        return;
      }
      setState(() {
        _releaseLoadFailed = false;
        _versionDetails = markdown;
        _releaseSnapshot = snapshot;
        _websiteVersion = snapshot.manifest.version;
        if (_canReplaceRoutineStatus) {
          _status = (strings) => _websiteVersion == null
              ? strings.updateDetailsLoaded
              : strings.latestVersionIs(_websiteVersion!);
        }
      });
    } catch (error) {
      if (!_isCurrentReleaseLoad(release, generation)) {
        return;
      }
      setState(() {
        _releaseLoadFailed = true;
        _versionDetails = '';
        if (_canReplaceRoutineStatus) {
          _status = (strings) => strings.updateLoadFailed;
        }
      });
    } finally {
      await installedRead;
      if (_isCurrentReleaseLoad(release, generation)) {
        setState(() {
          _loadingVersion = false;
        });
        _notifyAvailability();
      }
    }
  }

  bool _isCurrentReleaseLoad(FirmwareReleaseInfo release, int generation) {
    return mounted &&
        generation == _releaseLoadGeneration &&
        release.channel == _selectedRelease.channel;
  }

  void _cancelProvenanceRefresh() {
    ++_provenanceRefreshEpoch;
    _provenanceRetry?.cancel();
    _provenanceRetry = null;
    _provenanceRetriesRemaining = 0;
    _provenanceRefreshQueued = false;
  }

  void _restartProvenanceRefresh() {
    _cancelProvenanceRefresh();
    if (_provenanceVisible && _foreground && !_restoringOtaVerification) {
      unawaited(_refreshProvenance());
    }
  }

  Future<void> _refreshProvenance({bool retry = false}) {
    if (!mounted ||
        !_provenanceVisible ||
        !_foreground ||
        _isUpdateModal ||
        _pendingOtaVerification != null) {
      return Future<void>.value();
    }
    if (!retry) _provenanceRetriesRemaining = 10;
    _provenanceRetry?.cancel();
    _provenanceRetry = null;
    final pending = _provenanceRefreshFuture;
    if (pending != null) {
      // A return/reconnect gets one new read after the old bounded read ends.
      // Same-scope initialization and metadata reads share their result.
      if (_provenanceReadEpoch != _provenanceRefreshEpoch) {
        _provenanceRefreshQueued = true;
      }
      return pending;
    }
    final boardId = _targetBoardId;
    final connectionToken = widget.bleService.connectionSessionToken;
    final service = widget.bleService;
    final epoch = _provenanceReadEpoch = _provenanceRefreshEpoch;
    bool current() =>
        _isCurrentBoardRead(boardId, connectionToken) &&
        service == widget.bleService &&
        epoch == _provenanceRefreshEpoch &&
        !_isUpdateModal &&
        _pendingOtaVerification == null;
    late final Future<void> refresh;
    refresh = () async {
      try {
        final provenance = await service.fetchFirmwareProvenance(
          deviceId: boardId,
        );
        if (!current()) return;
        setState(() => _provenance = provenance);
        if (provenance.awaitingBoardReadiness &&
            _provenanceVisible &&
            _foreground &&
            service.isConnected &&
            _provenanceRetriesRemaining > 0) {
          --_provenanceRetriesRemaining;
          // Boot acceptance has no passive notification. Reuse the existing
          // read while this page is visible, with at most ten follow-ups.
          _provenanceRetry = Timer(const Duration(seconds: 1), () {
            _provenanceRetry = null;
            if (current() && _provenanceVisible && _foreground) {
              unawaited(_refreshProvenance(retry: true));
            }
          });
        }
      } finally {
        if (identical(_provenanceRefreshFuture, refresh)) {
          _provenanceRefreshFuture = null;
          if (_provenanceRefreshQueued) {
            _provenanceRefreshQueued = false;
            unawaited(_refreshProvenance());
          }
        }
      }
    }();
    _provenanceRefreshFuture = refresh;
    return refresh;
  }

  Future<void> _loadPersistedPreferences() async {
    bool allowBetaUpdates = false;
    try {
      final SharedPreferences prefs = await SharedPreferences.getInstance();
      allowBetaUpdates = prefs.getBool(allowBetaUpdatesKey) ?? false;
      _preferencesAvailable = true;
    } on MissingPluginException {
      _preferencesAvailable = false;
      allowBetaUpdates = await _fallbackPreferences.readBool(
        allowBetaUpdatesKey,
      );
    } catch (_) {
      _preferencesAvailable = false;
      allowBetaUpdates = await _fallbackPreferences.readBool(
        allowBetaUpdatesKey,
      );
    }

    if (!mounted) {
      return;
    }

    if (_useBetaFirmware == allowBetaUpdates) {
      return;
    }

    setState(() {
      _useBetaFirmware = allowBetaUpdates;
      _versionDetails = '';
      _websiteVersion = null;
      _boardVersion = null;
      _releaseSnapshot = null;
      _terminalUploadFailureBoardId = null;
      _showSupportAfterExhaustion = false;
      _status = (strings) => strings.channelChanged(_releaseLabel(strings));
    });
  }

  Future<void> _setAllowBetaUpdates(bool enabled) async {
    if (_isUpdateModal || _pendingOtaVerification != null) {
      return;
    }

    setState(() {
      _hasVerificationStatus = false;
      _useBetaFirmware = enabled;
      _versionDetails = '';
      _websiteVersion = null;
      _boardVersion = null;
      _releaseSnapshot = null;
      _terminalUploadFailureBoardId = null;
      _showSupportAfterExhaustion = false;
      _status = (strings) => strings.channelChanged(_releaseLabel(strings));
    });
    final Future<void> versionLoad = _loadVersionDetails();
    final Future<void> provenanceRefresh = _refreshProvenance();

    bool persisted = false;
    try {
      final SharedPreferences prefs = await SharedPreferences.getInstance();
      await prefs.setBool(allowBetaUpdatesKey, enabled);
      _preferencesAvailable = true;
      persisted = true;
    } on MissingPluginException {
      _preferencesAvailable = false;
    } catch (_) {
      _preferencesAvailable = false;
    }

    if (!_preferencesAvailable) {
      persisted = await _fallbackPreferences.writeBool(
        allowBetaUpdatesKey,
        enabled,
      );
    } else {
      await _fallbackPreferences.writeBool(allowBetaUpdatesKey, enabled);
    }

    if (!mounted) {
      return;
    }

    if (!_preferencesAvailable &&
        !persisted &&
        _loadingVersion &&
        _selectedRelease.channel ==
            (enabled
                ? FirmwareReleaseChannel.beta
                : FirmwareReleaseChannel.stable)) {
      setState(() {
        _status = (strings) =>
            strings.channelChangedUnsaved(_releaseLabel(strings));
      });
    }

    await Future.wait(<Future<void>>[versionLoad, provenanceRefresh]);
  }

  Future<void> _refreshBoardVersion() async {
    final service = widget.bleService;
    final readyAtStart = service.productReady;
    final boardId = _targetBoardId;
    final connectionToken = widget.bleService.connectionSessionToken;
    final String? boardVersion;
    try {
      boardVersion = await widget.bleService.fetchBoardFirmwareVersion(
        deviceId: boardId,
      );
    } catch (_) {
      // Reconnect can retire the session while this optional read is opening.
      // Keep unknown/current metadata without resolving an OTA outcome.
      return;
    }

    if (!identical(service, widget.bleService) ||
        (!readyAtStart && service.productReady) ||
        !_isCurrentBoardRead(boardId, connectionToken) ||
        _hasVerificationStatus ||
        _isUpdateModal) {
      return;
    }

    setState(() {
      _boardVersion = boardVersion;
      _versionBoardId = boardId;
      _versionConnectionToken = connectionToken;
    });
    _notifyAvailability();
  }

  void _notifyAvailability() {
    final currentBoard =
        widget.bleService.isConnected &&
        _versionBoardId == _targetBoardId &&
        _capabilitiesBoardId == _targetBoardId &&
        _versionConnectionToken == widget.bleService.connectionSessionToken &&
        _capabilitiesConnectionToken ==
            widget.bleService.connectionSessionToken;
    widget.onAvailabilityChanged?.call(
      FirmwareUpdateAvailability(
        installedVersion: _boardVersion,
        latestVersion: _releaseSnapshot?.manifest.version,
        supportsUpdate: _supportsUpdate && currentBoard,
        loading: _loadingVersion || _restoringOtaVerification || _isUpdateModal,
        snapshot: _releaseSnapshot,
        boardId: currentBoard ? _targetBoardId : null,
        connectionToken: currentBoard ? _versionConnectionToken : null,
      ),
    );
  }

  Future<void> _uploadFirmware({FirmwareReleaseSnapshot? snapshot}) async {
    if (_isUpdateModal ||
        _restoringOtaVerification ||
        widget.bleService.otaVerificationStorageUnavailable ||
        _pendingOtaVerification != null ||
        _loadingVersion ||
        _boardVersion == null ||
        _websiteVersion == null ||
        _releaseSnapshot == null) {
      return;
    }

    if (!widget.bleService.isConnected) {
      setState(() {
        _status = (strings) => strings.connectBeforeUpdate;
      });
      return;
    }
    if (!_supportsUpdate) return;

    _cancelProvenanceRefresh();
    widget.onUpdateActivityChanged(true);
    _uploadFlowActive = true;
    _transferRevealEpoch += 1;
    _transferRevealAttempted = false;
    final String boardId = _targetBoardId;
    final service = widget.bleService;
    final String? ownerIdentity = service.durableBoardIdentity;
    bool sameBoard() =>
        identical(service, widget.bleService) && _targetBoardId == boardId;

    try {
      setState(() {
        _resetTransferPresentation();
        _hasVerificationStatus = false;
        _terminalUploadFailureBoardId = null;
        _showSupportAfterExhaustion = false;
        _retryStatusVisible = false;
        _uploadProgress = 0;
        _downloadingFirmware = true;
        _status = (strings) => strings.preparingUpdate;
        _downloadProgress = 0;
      });

      snapshot ??= _releaseSnapshot;
      if (snapshot == null ||
          snapshot.release.channel != _selectedRelease.channel ||
          snapshot.manifest.version != _websiteVersion) {
        throw const FirmwareFetchException(
          'Refresh update details before starting the update.',
        );
      }
      final FirmwarePreparedFile prepared;
      prepared = await _downloadService.prepareFirmwareForUpdate(
        snapshot,
        onProgress: (double progress) {
          if (!mounted) {
            return;
          }
          setState(() {
            _downloadProgress = progress.clamp(0, 1);
          });
        },
      );
      if (!mounted) {
        return;
      }

      setState(() {
        _downloadingFirmware = false;
        _downloadProgress = 0;
        _uploadingFirmware = true;
        _retryStatusVisible = false;
        _status = (strings) => strings.startingInstallation;
      });

      final FirmwareReleaseSnapshot selectedSnapshot = snapshot;
      bool retryContextCurrent() =>
          mounted &&
          _foreground &&
          _uploadFlowActive &&
          identical(service, widget.bleService) &&
          (service.connectedId == null || service.connectedId == boardId) &&
          _pendingOtaVerification == null &&
          !service.otaVerificationStorageUnavailable;
      late OtaUploadResult upload;
      OtaResumeCheckpoint? checkpoint;
      var uploadNumber = 0;
      var consecutiveFailuresWithoutProgress = 0;
      var lastVerifiedResumeOffset = 0;
      while (true) {
        late int attemptConnectionToken;
        final readinessWait = Stopwatch()..start();
        while (true) {
          uploadNumber++;
          attemptConnectionToken = service.connectionSessionToken;
          var acceptedBegin = false;
          upload = await service.uploadFirmwareFile(
            deviceId: boardId,
            firmwareFile: prepared.file,
            manifest: selectedSnapshot.manifest,
            checkpoint: checkpoint,
            onProgress: (double progress) {
              if (!mounted) {
                return;
              }
              if (!acceptedBegin) {
                acceptedBegin = true;
                _acceptTransferStart(progress);
                return;
              }
              setState(() {
                // Transport completion is not post-boot success. Reserve 100% for
                // the exact image and runtime acceptance verification below.
                final double bounded = progress.clamp(0.0, .99).toDouble();
                _uploadProgress = bounded;
                _retryStatusVisible = false;
                _recordTransferProgress(progress);
                if (progress >= 1) {
                  _status = (strings) => strings.installingUpdate;
                }
              });
            },
            onStatus: (String message) {
              if (!mounted) {
                return;
              }
              if (_retryStatusVisible) return;
              setState(() {
                _status = (strings) => localizedUsesEnglish(strings)
                    ? simplifyFirmwareStatus(message)
                    : strings.installingUpdate;
              });
            },
          );
          if (uploadNumber == 1 ||
              upload is! OtaUploadFailed ||
              !upload.retryableReadiness ||
              ownerIdentity == null ||
              ownerIdentity.isEmpty ||
              !retryContextCurrent()) {
            break;
          }
          setState(() {
            _retryStatusVisible = true;
            _transferEstimate.reset();
            _status = (strings) => strings.firmwareReconnectingToRetry;
          });
          if (upload.detail == 'busy_digest') {
            await Future<void>.delayed(const Duration(milliseconds: 750));
            if (!retryContextCurrent()) break;
          }
          final remaining = const Duration(seconds: 25) - readinessWait.elapsed;
          if (remaining <= Duration.zero) break;
          final ready = await service
              .prepareFirmwareRetryConnection(
                deviceId: boardId,
                ownerIdentity: ownerIdentity,
                isCurrent: retryContextCurrent,
              )
              .timeout(remaining, onTimeout: () => false);
          if (!ready ||
              !retryContextCurrent() ||
              !service.productReady ||
              service.connectedId != boardId ||
              service.durableBoardIdentity != ownerIdentity) {
            break;
          }
          // No Begin was sent. Keep the same flash-attempt number.
        }
        if (upload is! OtaUploadFailed || !upload.retryableTransfer) break;
        final resume = upload.checkpoint;
        final acceptedResumeBytes = resume?.acceptedResumeBytes ?? 0;
        if (acceptedResumeBytes > lastVerifiedResumeOffset &&
            acceptedResumeBytes > 0 &&
            resume!.confirmedRxBytes >= acceptedResumeBytes) {
          lastVerifiedResumeOffset = acceptedResumeBytes;
          consecutiveFailuresWithoutProgress = 0;
        } else {
          consecutiveFailuresWithoutProgress++;
        }
        if (consecutiveFailuresWithoutProgress >= 3) break;
        if (!retryContextCurrent() ||
            ownerIdentity == null ||
            ownerIdentity.isEmpty) {
          break;
        }
        checkpoint = upload.checkpoint;
        setState(() {
          _retryStatusVisible = true;
          _transferEstimate.reset();
          _status = (strings) => strings.firmwareReconnectingToRetry;
        });
        final ready = await service.prepareFirmwareRetryConnection(
          deviceId: boardId,
          ownerIdentity: ownerIdentity,
          isCurrent: retryContextCurrent,
          previousConnectionToken: attemptConnectionToken,
          previousBootNonce: checkpoint?.sourceBootNonce,
        );
        if (!ready ||
            !retryContextCurrent() ||
            !service.productReady ||
            service.connectedId != boardId ||
            service.durableBoardIdentity != ownerIdentity) {
          if (mounted) {
            setState(() {
              _uploadingFirmware = false;
              if (!sameBoard()) return;
              _terminalUploadFailureBoardId = boardId;
              _showSupportAfterExhaustion = false;
              _retryStatusVisible = false;
              _transferringFirmware = false;
              _transferUiTick?.cancel();
              _transferUiTick = null;
              _status = (strings) => strings.reconnectFailed;
            });
          }
          return;
        }
      }

      if (upload is OtaUploadFinalized ||
          upload is OtaUploadPendingVerification) {
        // The service already retained the exact admitted target before End.
        // A screen may disappear during finalization without losing ownership.
        await _verifyPendingUpdate();
      } else if (mounted) {
        setState(() {
          _uploadingFirmware = false;
          if (!sameBoard()) return;
          _terminalUploadFailureBoardId = boardId;
          _retryStatusVisible = false;
          _transferringFirmware = false;
          _transferUiTick?.cancel();
          _transferUiTick = null;
          _showSupportAfterExhaustion =
              upload is OtaUploadFailed &&
              upload.retryableTransfer &&
              consecutiveFailuresWithoutProgress >= 3;
          _status = (strings) {
            if (_showSupportAfterExhaustion) {
              return strings.firmwareUpdateAttemptsExhausted;
            }
            if (upload case OtaUploadFailed(:final String detail)) {
              switch (detail) {
                case 'persist_failed':
                  return strings.updatePersistFailed;
                case 'persist_timeout':
                  return strings.updatePersistTimeout;
                case 'persist_not_ready':
                  return strings.updatePersistNotReady;
              }
            }
            return localizedUpdateDetail(
              strings,
              strings.updateFailedRecovery,
              upload.message,
            );
          };
        });
      }
    } catch (error) {
      final invalidPackage =
          error is FirmwareArtifactValidationException ||
          error is FirmwareFetchException &&
              error.cause is FirmwareArtifactValidationException;
      if (invalidPackage) debugPrint('Firmware package rejected: $error');
      if (mounted) {
        setState(() {
          _downloadingFirmware = false;
          _uploadingFirmware = false;
          if (!sameBoard()) return;
          _terminalUploadFailureBoardId = boardId;
          _showSupportAfterExhaustion = false;
          _retryStatusVisible = false;
          _transferringFirmware = false;
          _transferUiTick?.cancel();
          _transferUiTick = null;
          _status = (strings) => localizedUpdateDetail(
            strings,
            strings.updateBeforeUploadFailed,
            invalidPackage
                ? FirmwareArtifactValidationException.userMessage
                : 'Update canceled before upload: ${simplifyFirmwareStatus(error.toString())}',
          );
        });
      }
    } finally {
      _resetTransferPresentation();
      _uploadFlowActive = false;
      if (mounted) {
        setState(() {});
        if (!_verifyingFirmware) _releaseUpdateActivity();
      }
    }
  }

  Future<void> _verifyPendingUpdate() async {
    final OtaVerificationTarget? target = _pendingOtaVerification;
    if (target == null ||
        !mounted ||
        _verifyingFirmware ||
        widget.benchmarkProgress?.isRunning == true) {
      return;
    }
    final waitForReboot = widget.bleService.pendingOtaRebootExpected;
    _cancelProvenanceRefresh();
    widget.onRequestShowFirmwareTab();
    widget.onUpdateActivityChanged(true);
    if (mounted) {
      setState(() {
        _resetTransferPresentation();
        _uploadingFirmware = false;
        _verifyingFirmware = true;
        _terminalUploadFailureBoardId = null;
        _showSupportAfterExhaustion = false;
        _provenance = _unverifiedProvenanceFor(target.deviceId);
        _hasVerificationStatus = true;
        _status = (strings) => strings.waitingUpdateVerification;
      });
    }
    try {
      OtaPostRebootVerification verification = await _verifyPendingTarget(
        target,
        waitForReboot: waitForReboot,
      );
      if (!mounted) {
        return;
      }
      if ((verification is OtaPostRebootVerified ||
              verification is OtaPostRebootDifferentImage) &&
          !_isVerificationBoardConnected(target.deviceId)) {
        verification = const OtaPostRebootPending(
          'The board connection changed during verification; reconnect the original board and try again.',
        );
      }
      try {
        if (verification is OtaPostRebootVerified) {
          if (!await widget.bleService.clearPendingOtaVerification(target)) {
            throw StateError('The pending update changed during verification.');
          }
        } else if (verification is OtaPostRebootDifferentImage) {
          await widget.bleService.resolveFailedOtaVerification(
            target,
            verification,
          );
        }
      } catch (_) {
        verification = const OtaPostRebootPending(
          'The result could not be saved. Retry verification before another update.',
        );
      }
      if (!mounted) return;
      setState(() {
        _verifyingFirmware = false;
        _provenance = _unverifiedProvenanceFor(target.deviceId);
        _status = (strings) => localizedVerification(strings, verification);
        if (verification is OtaPostRebootVerified) {
          _uploadProgress = 1;
          _boardVersion = target.version;
        } else if (verification is OtaPostRebootDifferentImage) {
          _uploadProgress = 0;
          _boardVersion = verification.version;
        }
        if (widget.bleService.isConnected &&
            widget.bleService.connectedId == target.deviceId &&
            verification is! OtaPostRebootPending) {
          _versionBoardId = target.deviceId;
          _versionConnectionToken = widget.bleService.connectionSessionToken;
        }
      });
      _notifyAvailability();
      // Metadata is not part of the modal verification owner. Its completion
      // must not release a later verification's activity lock.
      if (waitForReboot && verification is! OtaPostRebootPending) {
        unawaited(_refreshCapabilities());
      }
      unawaited(_loadVersionDetails());
    } finally {
      if (mounted && !_uploadFlowActive) _releaseUpdateActivity();
    }
  }

  FirmwareProvenance _unverifiedProvenanceFor(String boardId) =>
      _isVerificationBoardConnected(boardId)
      ? FirmwareProvenance.unverified
      : FirmwareProvenance.offline;

  void _releaseUpdateActivity() {
    widget.onUpdateActivityChanged(false);
    // The upload or the reconnect verifier can be the last owner to finish.
    // Resume the visible board's lookup only after both have released it.
    unawaited(_refreshProvenance());
  }

  Future<OtaPostRebootVerification> _verifyPendingTarget(
    OtaVerificationTarget target, {
    required bool waitForReboot,
  }) async {
    try {
      if (widget.bleService.isConnected &&
          widget.bleService.connectedId != target.deviceId) {
        return const OtaPostRebootPending(
          'A different board is connected. Reconnect the original board to verify this update.',
        );
      }
      final bool reconnected =
          _isVerificationBoardConnected(target.deviceId) ||
          await widget.bleService.connect(target.deviceId);
      if (!mounted) {
        return const OtaPostRebootPending(
          'Post-reboot verification was canceled.',
        );
      }
      if (!waitForReboot) {
        if (!reconnected || !_isVerificationBoardConnected(target.deviceId)) {
          return const OtaPostRebootPending(
            'The original board did not reconnect. The update remains unverified; reconnect it and try again.',
          );
        }
        final capabilities = await widget.bleService.fetchDeviceCapabilities(
          deviceId: target.deviceId,
          refresh: true,
        );
        if (!mounted || !_isVerificationBoardConnected(target.deviceId)) {
          return const OtaPostRebootPending(
            'The board connection changed during verification; reconnect the original board and try again.',
          );
        }
        _capabilities = capabilities;
      }

      return await widget.bleService.verifyFirmwareAfterOta(
        deviceId: target.deviceId,
        uploadConnectionToken: target.uploadConnectionToken,
        expectedVersion: target.version,
        expectedImageSha256: target.imageSha256,
      );
    } catch (_) {
      return const OtaPostRebootPending(
        'Could not verify the installed update. Reconnect the original board and try again.',
      );
    }
  }

  bool _isVerificationBoardConnected(String deviceId) {
    return widget.bleService.isConnected &&
        widget.bleService.connectedId == deviceId;
  }

  String _benchmarkStatus(
    AppLocalizations strings,
    OtaBenchmarkProgress progress, {
    bool coarseProgress = false,
  }) {
    final kilobytes = NumberFormat('0.#', strings.localeName);
    final receivedBytes = coarseProgress && progress.totalBytes > 0
        ? (progress.receivedBytes * 4 ~/ progress.totalBytes) *
              progress.totalBytes ~/
              4
        : progress.receivedBytes;
    return switch (progress.phase) {
      OtaBenchmarkPhase.preparing => strings.connectionTestPreparing,
      OtaBenchmarkPhase.measuring => strings.connectionTestMeasuring(
        kilobytes.format(receivedBytes / 1000),
        kilobytes.format(progress.totalBytes / 1000),
      ),
      OtaBenchmarkPhase.uploading => strings.connectionTestUploading,
      OtaBenchmarkPhase.reconnecting => strings.connectionTestReconnecting,
      OtaBenchmarkPhase.verifying => strings.connectionTestVerifying,
      OtaBenchmarkPhase.ramComplete => strings.connectionTestComplete(
        kilobytes.format(progress.totalBytes / 1000),
      ),
      OtaBenchmarkPhase.updateComplete => strings.boardUpdateTestComplete,
      OtaBenchmarkPhase.failed => strings.connectionTestFailed,
    };
  }

  Future<void> _handlePullToRefresh() async {
    if (_isUpdateModal) {
      return;
    }
    if (_pendingOtaVerification != null) {
      await _verifyPendingUpdate();
      return;
    }

    await Future.wait(<Future<void>>[
      _loadVersionDetails(),
      _refreshProvenance(),
      _refreshCapabilities(refresh: true),
    ]);
  }

  @override
  Widget build(BuildContext context) {
    final strings = litchStrings(context);
    final theme = Theme.of(context);
    final benchmark = widget.benchmarkProgress;
    final bool updateAvailable =
        _supportsUpdate &&
        _boardVersion != null &&
        _websiteVersion != null &&
        isNewerFirmwareVersion(_websiteVersion!, _boardVersion!);
    final String title = updateAvailable
        ? strings.versionReady(_websiteVersion!)
        : _loadingVersion
        ? strings.checkingSoftware
        : strings.boardSoftware;
    final updatePanel = Column(
      crossAxisAlignment: CrossAxisAlignment.stretch,
      children: <Widget>[
        FirmwareProvenanceCard(
          provenance: _provenance,
          installedVersion: _currentInstalledVersion,
        ),
        const SizedBox(height: 12),
        FirmwareUpdateCard(
          allowBeta: _useBetaFirmware,
          channelChangeDisabled:
              _isUpdateModal ||
              _pendingOtaVerification != null ||
              _restoringOtaVerification ||
              widget.bleService.otaVerificationStorageUnavailable,
          updateDisabled:
              _isUpdateModal ||
              _pendingOtaVerification != null ||
              _restoringOtaVerification ||
              widget.bleService.otaVerificationStorageUnavailable ||
              _boardVersion == null ||
              _websiteVersion == null ||
              _loadingVersion ||
              _releaseSnapshot == null ||
              !_supportsUpdate,
          supportsFirmwareUpdate: _supportsUpdate,
          updateGuidance: _updateGuidance(strings),
          boardVersion: _boardVersion,
          latestVersion: _websiteVersion,
          downloading: benchmark == null && _downloadingFirmware,
          downloadProgress: _downloadProgress,
          uploading: benchmark == null && _uploadingFirmware,
          uploadProgress: _uploadProgress,
          transferInProgress: benchmark == null && _transferringFirmware,
          progressKey: _transferDisplayKey,
          elapsed: _transferClockStarted ? _transferElapsed : null,
          estimatedRemaining: _transferringFirmware && !_retryStatusVisible
              ? _transferEstimate.remainingAt(_transferElapsed)
              : null,
          transferStatusLabel: _retryStatusVisible && _transferringFirmware
              ? strings.firmwareReconnectingToRetry
              : null,
          verifying: _verifyingFirmware,
          status: benchmark == null
              ? _status(strings)
              : _benchmarkStatus(strings, benchmark),
          statusInProgress: benchmark?.isRunning ?? false,
          statusAnnouncement: benchmark?.isRunning == true
              ? _benchmarkStatus(strings, benchmark!, coarseProgress: true)
              : null,
          onAllowBetaChanged: _setAllowBetaUpdates,
          onUpdate: _uploadFirmware,
          onContactSupport:
              _showSupportAfterExhaustion &&
                  _terminalUploadFailureBoardId == _targetBoardId
              ? () => unawaited(
                  SupportReportScreen.open(
                    context,
                    bleService: widget.bleService,
                    boardId: _terminalUploadFailureBoardId,
                  ),
                )
              : null,
        ),
        if (_releaseLoadFailed && _pendingOtaVerification == null) ...<Widget>[
          const SizedBox(height: 8),
          Align(
            alignment: Alignment.centerLeft,
            child: OutlinedButton.icon(
              key: const ValueKey<String>('retry-update-details'),
              onPressed: _loadingVersion
                  ? null
                  : () => unawaited(_handlePullToRefresh()),
              icon: const Icon(Icons.refresh_rounded),
              label: Text(strings.tryAgain),
            ),
          ),
        ],
        if (_pendingOtaVerification != null) ...<Widget>[
          const SizedBox(height: 8),
          Semantics(
            button: true,
            label: strings.verifyUpdateSemantics,
            child: OutlinedButton.icon(
              onPressed: _isUpdateModal ? null : _verifyPendingUpdate,
              icon: const Icon(Icons.verified_outlined),
              label: Text(strings.verifyInstalledUpdate),
            ),
          ),
        ],
      ],
    );
    final notes = FirmwareReleaseNotesCard(
      beta: _selectedRelease.channel == FirmwareReleaseChannel.beta,
      originalContent:
          !_releaseLoadFailed &&
          _releaseSnapshot != null &&
          _versionDetails.trim().isNotEmpty,
      details: _releaseLoadFailed
          ? strings.notesUnavailable
          : _releaseSnapshot == null
          ? strings.notesNotLoaded
          : _versionDetails.trim().isEmpty
          ? strings.notesEmpty
          : _versionDetails,
    );
    final header = Column(
      crossAxisAlignment: CrossAxisAlignment.stretch,
      children: [
        if (updateAvailable) ...<Widget>[
          Text(
            strings.updateAvailableEyebrow,
            style: theme.textTheme.labelLarge?.copyWith(
              color: theme.colorScheme.secondary,
              fontWeight: FontWeight.w800,
              letterSpacing: 1,
            ),
          ),
          const SizedBox(height: 4),
        ],
        Semantics(
          header: true,
          child: Text(
            title,
            style:
                (updateAvailable
                        ? theme.textTheme.headlineSmall
                        : theme.textTheme.titleLarge)
                    ?.copyWith(fontWeight: FontWeight.w700),
          ),
        ),
        const SizedBox(height: 6),
        Text(
          strings.installedVersion(
            _boardVersion ?? strings.unknownLabel.toLowerCase(),
          ),
          style: theme.textTheme.bodyMedium?.copyWith(
            color: theme.colorScheme.onSurfaceVariant,
          ),
        ),
        const SizedBox(height: 16),
      ],
    );
    final footer = Padding(
      padding: const EdgeInsets.only(top: 12),
      child: Text(
        strings.appVersion(_appVersion ?? strings.unknownLabel.toLowerCase()),
        textAlign: TextAlign.center,
        style: theme.textTheme.bodySmall,
      ),
    );
    return Listener(
      onPointerDown: (_) => _trackTransferPointer(),
      onPointerUp: (_) => _releaseTransferPointer(),
      onPointerCancel: (_) => _releaseTransferPointer(),
      child: SafeArea(
        top: false,
        child: RefreshIndicator(
          key: const ValueKey<String>('firmware-safe-content'),
          onRefresh: _handlePullToRefresh,
          notificationPredicate: (ScrollNotification notification) {
            return !_isUpdateModal &&
                defaultScrollNotificationPredicate(notification);
          },
          child: ListView(
            padding: const EdgeInsets.fromLTRB(16, 8, 16, 28),
            physics: const AlwaysScrollableScrollPhysics(),
            children: [
              LayoutBuilder(
                builder: (context, constraints) {
                  final tablet = LitchWorkspaceGeometry.isTabletWindow(
                    MediaQuery.sizeOf(context),
                  );
                  final textScale =
                      MediaQuery.textScalerOf(context).scale(16) / 16;
                  const maxPanelWidth = 1080.0;
                  const columnGap = 24.0;
                  final columns =
                      tablet &&
                      constraints.maxWidth.clamp(0.0, maxPanelWidth) >=
                          2 * 384 * textScale.clamp(1.0, 2.0) + columnGap;
                  final content = Column(
                    crossAxisAlignment: CrossAxisAlignment.stretch,
                    children: [
                      header,
                      if (columns)
                        Row(
                          crossAxisAlignment: CrossAxisAlignment.start,
                          children: [
                            Expanded(child: updatePanel),
                            const SizedBox(width: columnGap),
                            Expanded(child: notes),
                          ],
                        )
                      else ...[
                        updatePanel,
                        const SizedBox(height: 12),
                        notes,
                      ],
                      footer,
                    ],
                  );
                  if (!columns) return LitchReadingPane(child: content);
                  return Align(
                    alignment: Alignment.topCenter,
                    child: SizedBox(width: maxPanelWidth, child: content),
                  );
                },
              ),
            ],
          ),
        ),
      ),
    );
  }
}
