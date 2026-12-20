"""Build legal, solution-independent UCI inputs with a known reversible clock."""

import chess


MASK = (1 << 32) - 1
MAX_UCI_SEED = (1 << 31) - 1


def move_hash(move):
    value = 2166136261
    for byte in move.encode("ascii"):
        value = ((value ^ byte) * 16777619) & MASK
    return (value + 0x9e3779b9) & MASK


def advance(seed, move):
    return (seed ^ ((move_hash(move) + (seed << 6) + (seed >> 2)) & MASK)) or 1


def starting_seeds(result, move):
    # For fixed low two input bits, solve the next bit from each low output
    # bit. Check the full word, including the board's normalization of zero.
    value = move_hash(move)
    for target in ((0, 1) if result == 1 else (result,)):
        for low in range(4):
            seed = low
            for bit in range(30):
                difference = seed ^ (value + (seed << 6) + (seed >> 2)) ^ target
                if difference & (1 << bit):
                    seed |= 1 << (bit + 2)
            if seed and advance(seed, move) == result:
                yield seed


def seeds(moves):
    candidates = {1}
    for move in reversed(moves):
        candidates = {s for value in candidates for s in starting_seeds(value, move)}
        if not candidates or len(candidates) > 4096:
            break
    else:
        allowed = [s for s in candidates if s <= MAX_UCI_SEED]
        if allowed:
            return min(allowed), 1
    # Some causal sequences have no seed preimage for 1. Choose a repeatable
    # test seed whose final value is also representable in the raw UCI control.
    for base in range(1, MAX_UCI_SEED, 65537):
        final = base
        for move in moves:
            final = advance(final, move)
        if final <= MAX_UCI_SEED:
            return base, final
    raise ValueError("no reproducible seed in the UCI range")


def real_history(moves):
    board = chess.Board()
    parent = None
    suffix = []
    for uci in moves:
        move = board.parse_uci(uci)
        if board.is_zeroing(move):
            parent = board.copy(stack=False)
            suffix = []
        if parent is not None:
            suffix.append(uci)
        board.push(move)
    return (parent, suffix) if parent is not None else None


def previous_boards(child, zeroing):
    for target, piece in sorted(child.piece_map().items()):
        if piece.color == child.turn:
            continue
        for origin in chess.scan_forward(~child.occupied & chess.BB_ALL):
            if piece.piece_type == chess.PAWN:
                if not zeroing:
                    continue
                victims = (None,) if chess.square_file(target) == chess.square_file(origin) else (chess.KNIGHT,)
            else:
                victims = (chess.KNIGHT, chess.PAWN) if zeroing else (None,)
            for victim in victims:
                parent = child.copy(stack=False)
                parent.turn = piece.color
                parent.ep_square = None
                parent.remove_piece_at(target)
                if victim:
                    parent.set_piece_at(target, chess.Piece(victim, child.turn))
                parent.set_piece_at(origin, piece)
                parent.halfmove_clock = 0
                parent.fullmove_number = max(1, child.fullmove_number - int(piece.color == chess.BLACK))
                move = chess.Move(origin, target)
                if not parent.is_valid() or not parent.is_legal(move) or parent.is_zeroing(move) != zeroing:
                    continue
                after = parent.copy(stack=False)
                after.push(move)
                if after.epd() == child.epd():
                    yield parent, move.uci()


def short_witness(board, quiet):
    # The historical and WAC records on this panel need zero or one quiet
    # move after the reset. Longer Hint clocks use real retained game moves.
    if quiet > 3:
        raise ValueError("synthetic search covers three reversible plies; use a retained game for longer clocks")
    for parent, move in previous_boards(board, quiet == 0):
        if not quiet:
            return parent, [move]
        prefix = short_witness(parent, quiet - 1)
        if prefix:
            return prefix[0], prefix[1] + [move]
    return None


def witness_records(rows, hints):
    histories = {f"hint-{r['game']}-{r['ply']}": r["moves"] for r in hints}
    result = {}
    for row in rows:
        board = chess.Board(row["fen"])
        recipe = real_history(histories[row["id"]]) if row["id"] in histories else None
        kind = "retained" if recipe else "legal_predecessor"
        if recipe is None:
            recipe = short_witness(board, board.halfmove_clock)
        if recipe is None:
            raise ValueError(f"no legal clock witness: {row['id']}")
        parent, moves = recipe
        # An imported predecessor disables the opening book/ramp. Fullmove is
        # presentation metadata and can distinguish a standard starting array.
        if parent.fen() == chess.STARTING_FEN:
            parent.fullmove_number = 2
        replay = parent.copy(stack=False)
        for index, uci in enumerate(moves):
            move = replay.parse_uci(uci)
            if replay.is_zeroing(move) != (index == 0):
                raise ValueError(f"invalid clock reset sequence: {row['id']}")
            replay.push(move)
        if replay.fen().split()[:5] != board.fen().split()[:5]:
            raise ValueError(f"rule position or clock differs: {row['id']}")
        initial, final = seeds(moves)
        result[row["id"]] = dict(kind=kind, parent=parent.fen(), moves=moves,
                                 initial_seed=initial, final_seed=final)
    return result
