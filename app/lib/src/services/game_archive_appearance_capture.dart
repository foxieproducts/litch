import '../models/current_game_line_state.dart';
import '../models/game_archive.dart';
import '../models/home_state_notification.dart';
import '../models/settings_state_wire_codec.dart';
import 'connection_session.dart';
import 'game_library_repository.dart';
import 'litch_ble_service.dart';

/// Optional first-observed theme capture, fenced around an authoritative pull.
/// History has no palette fields: never infer old colors from unrelated live
/// settings, and never replace an already saved observation.
class GameArchiveAppearanceCapture {
  GameArchiveAppearanceCapture({
    required this.repository,
    DateTime Function()? clock,
  }) : clock = clock ?? DateTime.now;
  final GameLibraryRepository repository;
  final DateTime Function() clock;

  Future<PendingGameArchiveAppearance?> begin({
    required LitchBleService ble,
    required String deviceId,
    required String boardIdentity,
    required bool Function() isCurrent,
    GameArchive? knownCurrentArchive,
  }) async {
    // Unsupported/late publishers must never delay ordinary chess history.
    // A later pull can retry after both typed states have arrived naturally.
    if (!ble.hasCurrentGameAppearancePublishers ||
        knownCurrentArchive?.appearance != null ||
        knownCurrentArchive?.status == GameArchiveStatus.completed ||
        !isCurrent()) {
      return null;
    }
    final generation = ble.connectionSessionToken;
    bool current() =>
        isCurrent() &&
        ble.isConnected &&
        ble.productReady &&
        ble.connectedId == deviceId &&
        ble.connectionSessionToken == generation;
    try {
      if (knownCurrentArchive != null) {
        final saved = await repository.findByBoardGameId(
          knownCurrentArchive.gameId,
        );
        if (!current() ||
            saved?.appearance != null ||
            saved?.status == GameArchiveStatus.completed) {
          return null;
        }
      }
      final session = await ble.openConnectionSession(deviceId);
      if (!current() || session == null) return null;
      final before = await _line(session);
      if (!current() || !before.present) return null;
      final palette = await _palette(session);
      final after = await _line(session);
      if (!current() || before.revision != after.revision || !after.present) {
        return null;
      }
      return PendingGameArchiveAppearance._(
        repository,
        ble,
        session,
        deviceId,
        boardIdentity,
        current,
        before.revision,
        palette,
        clock().toUtc(),
      );
    } catch (_) {
      // Unsupported publishers and optional read failures leave a neutral
      // archive; they never invalidate the independent chess-history pull.
      return null;
    }
  }
}

class PendingGameArchiveAppearance {
  PendingGameArchiveAppearance._(
    this.repository,
    this.ble,
    this.session,
    this.deviceId,
    this.boardIdentity,
    this.isCurrent,
    this.linePublication,
    this.palette,
    this.observedAt,
  );
  final GameLibraryRepository repository;
  final LitchBleService ble;
  final ConnectionSession session;
  final String deviceId;
  final String boardIdentity;
  final bool Function() isCurrent;
  final int linePublication;
  final SettingsStateSnapshot palette;
  final DateTime observedAt;

  Future<void> finish({
    required GameArchive? archive,
    required bool acknowledged,
  }) async {
    if (!acknowledged ||
        archive == null ||
        archive.appearance != null ||
        archive.origin != GameArchiveOrigin.board ||
        !isCurrent()) {
      return;
    }
    // An old completed record has no historical palette evidence. Do not
    // backfill it on a later reconnect after somebody changed board settings.
    if (archive.status == GameArchiveStatus.completed &&
        archive.createdAt.isBefore(observedAt)) {
      return;
    }
    try {
      final currentPalette = await _palette(session);
      if (!isCurrent() || !_samePalette(palette, currentPalette)) return;
      final homeConfirmed = await ble.requestCurrentHomeStateSnapshot(deviceId);
      if (!isCurrent() || !homeConfirmed) return;
      final home = ble.latestHomeState;
      if (home == null ||
          _positionKey(home.position.fen) !=
              _positionKey(archive.positions.last.fen) ||
          home.gameStatus.duckSquare != archive.positions.last.duckSquare) {
        return;
      }
      final line = await _line(session);
      if (!isCurrent() || !line.present || line.revision != linePublication) {
        return;
      }
      final appearance = ArchivedGameAppearance(
        boardIdentity: boardIdentity,
        gameId: archive.gameId,
        lineRevision: archive.lineRevision,
        settingsRevision: currentPalette.settingsRevision,
        observedAt: observedAt,
        firstPlayer: palette.values['GAME_FIRST_PLAYER']! as int,
        p1EndPieceWheel: palette.values['P1_END_PIECE_WHEEL']! as int,
        p2EndPieceWheel: palette.values['P2_END_PIECE_WHEEL']! as int,
      );
      await repository.captureCurrentBoardAppearance(
        expected: archive,
        appearance: appearance,
        isCurrent: isCurrent,
      );
    } catch (_) {
      // Optional decoration must not turn an acknowledged game into a failed
      // import or conceal fresh current-line authority from its owner.
    }
  }
}

Future<CurrentGameLineState> _line(ConnectionSession session) =>
    session.readStateSnapshot<CurrentGameLineState>(
      code: CurrentGameLineState.stateCode,
      timeout: const Duration(seconds: 2),
      accept: (packet) => packet.code == CurrentGameLineState.stateCode
          ? CurrentGameLineState.tryParse(
              revision: packet.sequence,
              body: packet.body,
            )
          : null,
    );

Future<SettingsStateSnapshot> _palette(ConnectionSession session) =>
    session.readStateSnapshot<SettingsStateSnapshot>(
      code: SettingsStateWireCodec.playerPaletteStateCode,
      timeout: const Duration(seconds: 2),
      accept: (packet) =>
          packet.code == SettingsStateWireCodec.playerPaletteStateCode
          ? SettingsStateWireCodec.tryDecodePlayerPalette(packet.body)
          : null,
    );

bool _samePalette(SettingsStateSnapshot a, SettingsStateSnapshot b) =>
    // The revision covers the entire settings document, including history
    // persistence. Unrelated writes may advance it without changing this
    // coherent palette; retain the final observed revision as provenance.
    (a.settingsRevision == b.settingsRevision ||
        isNewerHomeStateSequence(b.settingsRevision, a.settingsRevision)) &&
    a.values['GAME_FIRST_PLAYER'] == b.values['GAME_FIRST_PLAYER'] &&
    a.values['P1_END_PIECE_WHEEL'] == b.values['P1_END_PIECE_WHEEL'] &&
    a.values['P2_END_PIECE_WHEEL'] == b.values['P2_END_PIECE_WHEEL'];

// Home historically clamps counters differently. Occupancy, side, castling and
// en-passant must still match; the archived six-field FEN remains untouched.
String _positionKey(String fen) =>
    fen.trim().split(RegExp(r'\s+')).take(4).join(' ');
