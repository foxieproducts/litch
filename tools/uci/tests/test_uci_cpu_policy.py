"""Exercise the real UCI executable with the board's optional CPU policy."""

import json
import os
from pathlib import Path
import random
import subprocess
import unittest

import chess


NODE_CAPS = (0, 256, 4096, 180000, 210000, 225000,
             300000, 360000, 540000, 810000, 1200000, 1800000)
DEPTH_CAPS = (0, 1, 2, 4, 6, 7, 8, 9, 11, 12, 14, 16)
THINK_MS_CAPS = (0, 900, 900, 630, 1400, 2800,
                 4900, 7000, 10500, 17500, 28000, 60000)
RAMPS = {
    1: (1, 1, 1, 1), 2: (2, 2, 2, 2), 3: (3, 3, 3, 3),
    4: (3, 3, 4, 4), 5: (3, 4, 5, 5), 6: (3, 4, 6, 6),
    7: (3, 5, 7, 7), 8: (3, 5, 8, 8), 9: (3, 6, 9, 9),
    10: (3, 6, 10, 10), 11: (3, 7, 11, 11),
}
OPENING = 'e2e4 e7e5 g1f3 b8c6 f1b5 a7a6 b5a4'.split()
MATE_FENS = (
    '7k/5Q2/6K1/8/8/8/8/8 w - - 0 1',
    '8/8/8/8/8/6k1/5q2/7K b - - 0 1',
)


class CpuPolicyTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.binary = Path(os.environ.get('LITCH_UCI_PATH', 'build/uci/litch_uci'))
        if not cls.binary.is_file():
            raise RuntimeError('Build litch_uci and set LITCH_UCI_PATH to its executable')

    def run_uci(self, commands):
        result = subprocess.run(
            [str(self.binary.resolve())],
            input='\n'.join(['uci', *commands, 'quit']) + '\n',
            text=True, capture_output=True, timeout=30, check=True)
        samples = []
        pending = None
        for line in result.stdout.splitlines():
            if line.startswith('info string {'):
                data = json.loads(line.removeprefix('info string '))
                if data.get('cpu_sample'):
                    pending = data
            elif line.startswith('bestmove '):
                samples.append({'bestmove': line.split()[1], 'info': pending})
                pending = None
        self.assertEqual(len(samples), sum(c.startswith('go') for c in commands), result.stdout)
        return samples

    @staticmethod
    def options(level=11, seed=5, policy=True):
        return [f'setoption name Difficulty value {level}',
                f'setoption name Seed value {seed}',
                f'setoption name LitchCpuPolicy value {str(policy).lower()}']

    def assert_legal(self, sample, board):
        self.assertNotEqual(sample['bestmove'], '0000')
        self.assertIn(chess.Move.from_uci(sample['bestmove']), board.legal_moves)

    def test_all_full_profiles_and_both_sides(self):
        # An immediate mate keeps this inexpensive while running all real caps.
        for level in range(1, 12):
            for fen in MATE_FENS:
                with self.subTest(level=level, fen=fen):
                    sample, = self.run_uci(self.options(level) + [f'position fen {fen}', 'go'])
                    info = sample['info']
                    self.assert_legal(sample, chess.Board(fen))
                    self.assertEqual((info['selected_level'], info['profile_level']), (level, level))
                    self.assertEqual(info['max_nodes'], NODE_CAPS[level])
                    self.assertEqual(info['max_depth'], DEPTH_CAPS[level])
                    self.assertEqual(info['max_think_ms'], THINK_MS_CAPS[level])
                    self.assertEqual(info['first_root_node_reserve'], min(16384, NODE_CAPS[level]))
                    self.assertEqual(info['seed'], 5)
                    self.assertTrue(info['cpu_policy'])
                    self.assertFalse(info['novice_substitution'])
                    self.assertFalse(info['policy_rejected'])
                    self.assertEqual(sample['bestmove'], info['searched_move'])

    def test_all_opening_ramps_for_white_and_black(self):
        for level, expected in RAMPS.items():
            for black in (False, True):
                commands = self.options(level)
                boards = []
                for turn in range(4):
                    prefix = OPENING[:2 * turn + int(black)]
                    commands += ['position startpos moves ' + ' '.join(prefix), 'go depth 1']
                    board = chess.Board()
                    for move in prefix:
                        board.push_uci(move)
                    boards.append(board)
                samples = self.run_uci(commands)
                for sample, board, profile in zip(samples, boards, expected):
                    self.assert_legal(sample, board)
                    self.assertEqual(sample['info']['profile_level'], profile)
                    self.assertEqual(sample['info']['max_nodes'], NODE_CAPS[profile])
                    self.assertEqual(sample['info']['max_think_ms'],
                                     THINK_MS_CAPS[level])
                    self.assertTrue(sample['info']['opening_history'])
                    self.assertEqual(sample['info']['opening_plies'], len(board.move_stack))
                    self.assertEqual(sample['info']['reversible_halfmoves'], board.halfmove_clock)

    def test_opt_in_preserves_full_profile_diagnostics(self):
        sample, = self.run_uci(self.options(policy=False) + ['position startpos', 'go depth 1'])
        self.assertEqual(sample['info']['profile_level'], 11)
        self.assertFalse(sample['info']['opening_history'])
        self.assertEqual(sample['info']['reversible_halfmoves'], 65535)
        self.assertEqual(sample['info']['max_nodes'], NODE_CAPS[11])
        self.assertFalse(sample['info']['cpu_policy'])
        self.assertFalse(sample['info']['novice_substitution'])

    def test_novice_static_horizons_keep_best_move_for_both_sides(self):
        for level, seed in ((1, 2), (2, 3)):
            for black in (False, True):
                # Imported FEN keeps the controlled seed independent of replay.
                board = chess.Board()
                if black:
                    board.push_uci('e2e4')
                sample, = self.run_uci(self.options(level, seed) + [
                    'position fen ' + board.fen(), 'go'])
                self.assert_legal(sample, board)
                self.assertFalse(sample['info']['novice_substitution'])
                self.assertTrue(sample['info']['static_leaf_only'])
                self.assertTrue(sample['info']['preliminary_only'])
                self.assertEqual(sample['info']['completed_root_depth'], level)
                self.assertFalse(sample['info']['policy_rejected'])
                self.assertEqual(sample['bestmove'], sample['info']['searched_move'])

    def test_newgame_resets_opening_stage_and_seed_without_position(self):
        initial, late, reset = self.run_uci(self.options() + [
            'position startpos', 'go depth 1',
            'position startpos moves ' + ' '.join(OPENING), 'go depth 1',
            'ucinewgame', 'go depth 1'])
        self.assertEqual(initial, reset)
        self.assertEqual(late['info']['profile_level'], 11)
        self.assertNotEqual(late['info']['seed'], initial['info']['seed'])

    def test_replayed_threefold_root_has_no_stale_or_fabricated_seed(self):
        # Two complete knight cycles make the start position a third occurrence.
        cycles = 'g1f3 g8f6 f3g1 f6g8 g1f3 g8f6 f3g1 f6g8'
        drawn, fresh = self.run_uci(self.options(level=11) + [
            f'position startpos moves {cycles}', 'go depth 1',
            'position fen ' + chess.STARTING_FEN, 'go depth 1'])
        self.assertEqual(drawn['bestmove'], '0000')
        self.assertEqual(fresh['bestmove'], fresh['info']['searched_move'])
        self.assert_legal(fresh, chess.Board())
        invalid = subprocess.run(
            [str(self.binary.resolve())], input='\n'.join([
                'uci', *self.options(level=11), f'position startpos moves {cycles}',
                'go depth 1', f'position startpos moves {cycles} not-a-move',
                'go depth 1', 'quit']) + '\n', text=True, capture_output=True,
            timeout=30, check=True)
        self.assertEqual(invalid.stdout.splitlines()[-1], 'bestmove 0000', invalid.stdout)

    def test_replayed_third_occurrence_rejects_win_and_saves_losing_side(self):
        winning_fen = '8/6k1/8/8/1Q6/8/8/1K6 w - - 0 1'
        winning_line = 'b4f4 g7h8 f4b8 h8g7 b8f4 g7g8 f4b4 g8g7'
        winning, = self.run_uci(self.options(level=11) + [
            f'position fen {winning_fen} moves {winning_line}', 'go depth 1'])
        self.assert_legal(winning, chess.Board(
            '8/6k1/8/8/1Q6/8/8/1K6 w - - 8 5'))
        self.assertNotEqual(winning['bestmove'], 'b4f4')
        self.assertGreater(winning['info']['best_score'], 0)

        losing_fen = '4k3/8/8/8/8/8/8/3QK3 b - - 0 1'
        losing_line = 'e8f8 e1f2 f8g8 f2e1 g8f8 e1e2 f8e8 e2e1'
        losing, = self.run_uci(self.options(level=11) + [
            f'position fen {losing_fen} moves {losing_line}', 'go depth 1'])
        self.assert_legal(losing, chess.Board(
            '4k3/8/8/8/8/8/8/3QK3 b - - 8 5'))
        self.assertEqual(losing['bestmove'], 'e8f8')
        self.assertEqual(losing['info']['best_score'], 0)

    def test_seed_option_order_and_repeated_position_are_equivalent(self):
        for prefix in (OPENING[:3], OPENING[:6]):
            position = 'position startpos moves ' + ' '.join(prefix)
            before, repeated = self.run_uci(self.options(seed=17) + [
                position, 'go depth 1', position, 'go depth 1'])
            after, = self.run_uci(self.options(seed=1) + [
                position, 'setoption name Seed value 17', 'go depth 1'])
            self.assertEqual(before, repeated)
            self.assertEqual(before, after)
            self.assertNotEqual(before['info']['seed'], 17)

    def test_promotion_replay_hashes_canonical_committed_text(self):
        for fen, move in (
            ('7k/P7/8/8/8/8/8/7K w - - 0 1', 'a7a8'),
            ('7k/8/8/8/8/8/p7/7K b - - 0 1', 'a2a1'),
        ):
            for suffix in ('q', 'n'):
                spellings = [move + suffix, move + suffix.upper()]
                if suffix == 'q':
                    spellings.append(move)  # Existing engine defaults to Queen.
                samples = [self.run_uci(self.options(level=3) + [
                    f'position fen {fen} moves {spelling}', 'go depth 1'])[0]
                    for spelling in spellings]
                for sample in samples[1:]:
                    self.assertEqual(sample, samples[0])

    def test_imported_initial_fen_uses_full_profile(self):
        sample, = self.run_uci(self.options() + [
            'position fen ' + chess.STARTING_FEN, 'go depth 1'])
        self.assertEqual(sample['info']['profile_level'], 11)

    def test_small_cap_completes_the_escaped_first_root(self):
        fen = '4r1k1/r3q2p/p5p1/1pp5/4p1bN/4Q1P1/1P1N1PB1/R3R1K1 b - - 5 31'
        sample, = self.run_uci(self.options(level=4, seed=1) + [
            'position fen ' + fen, 'go nodes 11200 depth 6'])
        self.assert_legal(sample, chess.Board(fen))
        self.assertEqual(sample['bestmove'], 'e8d8')
        self.assertEqual(sample['info']['searched_move'], 'e8d8')
        self.assertEqual(sample['info']['max_nodes'], 11200)
        self.assertEqual(sample['info']['first_root_node_reserve'], 11200)
        self.assertEqual(sample['info']['nodes'], 11200)
        self.assertTrue(sample['info']['preliminary_only'])
        self.assertEqual(sample['info']['completed_root_depth'], 2)
        self.assertFalse(sample['info']['novice_substitution'])

    def test_explicit_work_cap_retains_seed_or_completed_root(self):
        fen = '4r1k1/r3q2p/p5p1/1pp5/4p1bN/4Q1P1/1P1N1PB1/R3R1K1 b - - 5 31'
        for cap, preliminary, depth, source, root in (
                (1, False, 0, 2, 5),
                (11200, True, 2, 0, 2),
                (16384, False, None, 0, 3)):
            with self.subTest(cap=cap):
                sample, = self.run_uci(self.options(level=4, seed=1) + [
                    'position fen ' + fen, f'go nodes {cap} depth 6'])
                self.assert_legal(sample, chess.Board(fen))
                self.assertEqual(sample['info']['nodes'], cap)
                self.assertEqual(sample['info']['first_root_node_reserve'], min(cap, 16384))
                self.assertEqual(sample['info']['preliminary_only'], preliminary)
                if depth is None:
                    self.assertGreaterEqual(sample['info']['completed_root_depth'], 1)
                else:
                    self.assertEqual(sample['info']['completed_root_depth'], depth)
                self.assertEqual(sample['info']['decision_source'], source)
                self.assertEqual(sample['info']['root_kind'], root)

    def test_reply_aware_roots_recover_both_level_seven_forfeits(self):
        cases = (
            ('rn5r/1pp1kNb1/6pp/1B3b2/N1QPn3/4P3/PPK2P1P/R1B4q w - - 4 19', 'c4c7'),
            ('r1bq1rk1/1pp4p/2n2p1p/2bNp3/2Pp4/Pp1P1NPP/3QPPB1/1R3RK1 b - - 1 15', 'a8a3'),
        )
        for fen, expected in cases:
            with self.subTest(fen=fen):
                sample, = self.run_uci(self.options(level=7, seed=1) + [
                    'position fen ' + fen, 'go nodes 19200 depth 9'])
                self.assert_legal(sample, chess.Board(fen))
                self.assertEqual(sample['bestmove'], expected)
                self.assertEqual(sample['info']['searched_move'], expected)
                self.assertEqual(sample['info']['nodes'], 19200)
                self.assertEqual(sample['info']['completed_root_depth'], 2)
                self.assertTrue(sample['info']['preliminary_only'])
                self.assertFalse(sample['info']['novice_substitution'])
                self.assertFalse(sample['info']['policy_rejected'])

    def test_unavailable_analysis_is_not_novice_substitution(self):
        # A terminal position has no usable move; reserve work cannot fabricate one.
        sample, = self.run_uci(self.options(level=1, seed=2) + [
            'position fen k7/1Q6/2K5/8/8/8/8/8 b - - 0 1', 'go nodes 1 depth 1'])
        self.assertEqual(sample['bestmove'], '0000')
        self.assertEqual(sample['info']['searched_move'], '')
        self.assertFalse(sample['info']['novice_substitution'])
        self.assertFalse(sample['info']['policy_rejected'])


@unittest.skipUnless(os.environ.get('LITCH_UCI_QUICK_PATH'), 'requires a quick Classic policy build')
class QuickCpuPolicyTest(unittest.TestCase):
    run_uci = CpuPolicyTest.run_uci
    options = staticmethod(CpuPolicyTest.options)
    assert_legal = CpuPolicyTest.assert_legal

    @classmethod
    def setUpClass(cls):
        cls.binary = Path(os.environ['LITCH_UCI_QUICK_PATH'])

    def test_profiles_apply_on_the_first_move_and_imported_positions(self):
        for level in range(1, 12):
            samples = self.run_uci(self.options(level) + [
                'position startpos', 'go nodes 512',
                'position fen ' + MATE_FENS[0], 'go nodes 512'])
            for sample, board in zip(samples, (chess.Board(), chess.Board(MATE_FENS[0]))):
                self.assert_legal(sample, board)
                info = sample['info']
                self.assertIn(info['cpu_policy_id'], ('classic-quick-v2-60s', 'classic-quick-v2-30s'))
                level11_ms = 59750 if info['cpu_policy_id'].endswith('60s') else 29750
                self.assertEqual(info['profile_level'], level)
                self.assertEqual(info['max_think_ms'], 100 if level <= 2 else 300 if level <= 10 else level11_ms)
                self.assertEqual(info['static_leaf_only'], level <= 10)
                self.assertEqual(info['max_depth'], 1 if level <= 2 else 2 if level <= 10 else 16)
                self.assertLessEqual(info['nodes'], min(info['max_nodes'], 512))
                if level == 11:
                    self.assertEqual(sample['bestmove'], info['searched_move'])

    def test_stack_limit_stat_counts_only_real_guarded_search_leaves(self):
        fen = 'r3k2r/p1ppqpb1/bn2pnp1/3PN3/1p2P3/2N2Q1p/PPPBBPPP/R3K2R w KQkq - 0 1'
        early, later, fresh = self.run_uci(self.options(11) + [
            'position fen ' + fen, 'go nodes 1', 'go nodes 65536',
            'setoption name Difficulty value 1', 'position startpos', 'go'])
        if not later['info']['search_policy'].startswith('esp32-rust-search'):
            self.skipTest('requires a Rust search with its production stack guard')
        for sample in (early, later, fresh):
            self.assertGreaterEqual(sample['info']['stack_limited_nodes'], 0)
            self.assertLessEqual(sample['info']['stack_limited_nodes'], sample['info']['nodes'])
        self.assertEqual(early['info']['stack_limited_nodes'], 0)
        self.assertGreater(later['info']['stack_limited_nodes'], 0)
        self.assertEqual(fresh['info']['stack_limited_nodes'], 0)

    def test_seeded_novice_choices_keep_the_search_evidence(self):
        board = chess.Board('7k/P7/8/8/8/8/8/7K w - - 0 1')
        commands = ['setoption name Seed value ' + str(seed) for seed in range(1, 161)]
        commands = [item for seed in commands for item in (seed, 'go')]
        samples = self.run_uci(self.options(1) + ['position fen ' + board.fen()] + commands)
        played = set()
        for sample in samples:
            self.assert_legal(sample, board)
            info = sample['info']
            self.assertIn(chess.Move.from_uci(info['searched_move']), board.legal_moves)
            self.assertEqual(info['completed_root_depth'], 1)
            played.add(sample['bestmove'])
            if info['novice_substitution']:
                self.assertEqual(info['played_source'], 'novice')
                self.assertFalse(info['best_score_valid'])
                self.assertNotEqual(sample['bestmove'], info['searched_move'])
        self.assertTrue({'a7a8n', 'a7a8r', 'a7a8b'} <= played)
        repeated = self.run_uci(self.options(1) + ['position fen ' + board.fen()] + commands)
        self.assertEqual(samples, repeated)

    def test_starting_book_preserves_the_difficulty_distribution(self):
        # A sampled choice can coincide with the searched move (one in twenty
        # legal moves at the opening). Check the actual moves the user gets.
        seeds = range(1, 257)
        for level in range(1, 11):
            commands = self.options(level) + ['position startpos']
            for seed in seeds:
                commands += [f'setoption name Seed value {seed}', 'go']
            samples = self.run_uci(commands)
            percent = samples[0]['info']['novice_random_percent']
            target = percent / 100 * 19 / 20
            actual = sum(s['info']['novice_substitution'] for s in samples) / len(samples)
            self.assertAlmostEqual(actual, target, delta=0.08)
            self.assertTrue(all(s['info']['profile_level'] == level and s['info']['opening_history']
                                for s in samples))

    def test_major_piece_seed_distinguishes_unknown_and_replayed_clocks(self):
        # Each position in this legal history is unique. The initial pawn
        # capture establishes the clock; no later ply resets it.
        start = '8/8/8/4k3/8/8/p7/R3K3 w - - 0 1'
        board = chess.Board(start)
        board.push_uci('a1a2')
        seen = {board.board_fen() + str(board.turn)}
        rng = random.Random(65)
        for _ in range(99):
            moves = list(board.legal_moves)
            rng.shuffle(moves)
            for move in moves:
                if board.is_capture(move):
                    continue
                board.push(move)
                key = board.board_fen() + str(board.turn)
                if key not in seen and not board.is_game_over():
                    seen.add(key)
                    break
                board.pop()
            else:
                self.fail('fixture ran out of reversible moves')
        self.assertFalse(any(board.san(m).endswith('#') for m in board.legal_moves))
        replay = ' '.join(m.uci() for m in board.move_stack)
        unknown, known = self.run_uci(self.options(11) + [
            'position fen ' + board.fen(), 'go nodes 1',
            'position fen ' + start + ' moves ' + replay, 'go nodes 1'])
        self.assertEqual((unknown['info']['reversible_halfmoves'], known['info']['reversible_halfmoves']),
                         (65535, 99))
        for sample in (unknown, known):
            self.assert_legal(sample, board)
            self.assertEqual(sample['info']['played_source'], 'seed')
        policy = known['info']['search_policy']
        conversion = known['info'].get('major_piece_conversion', policy in ('classic-major-piece-v1', 'classic-major-piece-rfp-v1'))
        if conversion:
            self.assertGreater(unknown['info']['best_score'], 2400)
            self.assertEqual(known['info']['best_score'], 0)
        else:
            self.assertIn(policy, ('classic-original', 'classic-rfp-v1', 'esp32-rust-search-v1',
                                   'esp32-rust-search-mate-threat-v1'))
            self.assertEqual(unknown['info']['best_score'], known['info']['best_score'])

    def test_unfinished_roots_and_analysis_do_not_substitute(self):
        samples = self.run_uci(self.options(1) + ['position startpos', 'go nodes 1',
            'setoption name LitchCpuPolicy value false', 'go'])
        self.assertEqual(samples[0]['info']['played_source'], 'seed')
        self.assertEqual(samples[0]['info']['completed_root_depth'], 0)
        for sample in samples:
            self.assert_legal(sample, chess.Board())
            self.assertFalse(sample['info']['novice_substitution'])
            self.assertEqual(sample['bestmove'], sample['info']['searched_move'])


if __name__ == '__main__':
    unittest.main()
