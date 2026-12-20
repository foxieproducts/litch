#!/usr/bin/env python3
"""Offline shared-session policy, parsing and read-only admission tests."""
import io
import sys
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import Mock, patch

import chess

sys.path.insert(0, str(Path(__file__).resolve().parents[3]))
from tools.elo.s3_engine_compare import uci_session as shared


class ProfileTest(unittest.TestCase):
    def test_defaults_and_stock_identity_are_distinct(self):
        current, stock = shared.CurrentProfile(), shared.StockProfile()
        self.assertEqual((current.default_tt, current.max_movetime_ms), (426, 60000))
        self.assertEqual((stock.default_tt, stock.max_movetime_ms), (1365, 120000))
        current.check_status({})
        stock.check_status({'stock': '1'})
        with self.assertRaises(ValueError):
            current.check_status({'stock': '1'})
        with self.assertRaises(ValueError):
            stock.check_status({})

    def test_only_stock_resets_firmware_and_protects_live_tt(self):
        with patch.object(shared.console, 'query', return_value=['BENCH newgame ok']) as query:
            shared.CurrentProfile().new_game('link')
            query.assert_not_called()
            shared.StockProfile().new_game('link')
            query.assert_called_once_with('link', 'bench newgame')
        shared.CurrentProfile().check_tt_change(True, 426, 1365)
        stock = shared.StockProfile()
        stock.check_tt_change(True, 1365, 1365)
        stock.check_tt_change(False, 1365, 426)
        with self.assertRaises(ValueError):
            stock.check_tt_change(True, 1365, 426)

    def test_stock_history_is_complete_chunked_and_bounded(self):
        board = chess.Board()
        for move in ['g1f3', 'g8f6', 'f3g1', 'f6g8'] * 64:
            board.push_uci(move)
        submitted = []

        def query(link, command):
            if command.startswith('bench history-start '):
                self.assertEqual(command, 'bench history-start ' + chess.STARTING_FEN)
                return ['BENCH history ok']
            chunk = command.split()[2:]
            self.assertLessEqual(len(chunk), 24)
            submitted.extend(chunk)
            return [f'BENCH history pushed={len(chunk)} total={len(submitted)}']

        stock = shared.StockProfile()
        with patch.object(shared.console, 'query', side_effect=query):
            stock.prepare_history('link', board, 'rust')
        self.assertEqual(submitted, [move.uci() for move in board.move_stack])
        stock.check_search_status({'rust_active_tt': '1365', 'history': '256'}, board, 'rust', 1365)
        board.push_uci('g1f3')
        with patch.object(shared.console, 'query') as query:
            with self.assertRaisesRegex(ValueError, '256'):
                stock.prepare_history('link', board, 'rust')
            query.assert_not_called()
            stock.prepare_history('link', board, 'product')
            shared.CurrentProfile().prepare_history('link', board, 'rust')
            query.assert_not_called()

    def test_wrong_history_or_tt_receipt_is_rejected(self):
        stock = shared.StockProfile()
        board = chess.Board()
        for status in ({'rust_active_tt': '426', 'history': '0'},
                       {'rust_active_tt': '1365', 'history': '1'}):
            with self.assertRaises(ValueError):
                stock.check_search_status(status, board, 'rust', 1365)


class ParsingAndAdmissionTest(unittest.TestCase):
    def test_position_and_limit_parsing(self):
        board = shared.parse_position('startpos moves e2e4 e7e5'.split())
        self.assertEqual(len(board.move_stack), 2)
        self.assertEqual(shared.parse_go(['nodes', '8192'], 60000), ('nodes', 8192))
        self.assertEqual(shared.parse_go(['movetime', '120000'], 120000), ('ms', 120000))
        for tokens in ([], ['fen'], ['startpos', 'moves', 'e2e5']):
            with self.assertRaises(ValueError):
                shared.parse_position(tokens)
        for tokens in (['movetime'], ['nodes', '0'], ['nodes', '2000001'], ['movetime', '60001']):
            with self.assertRaises(ValueError):
                shared.parse_go(tokens, 60000)

    def test_identity_failure_precedes_any_diagnostic_write(self):
        args = SimpleNamespace(device='ABCDEF123456', port='fake')
        link = Mock()
        session = shared.SerialSession(args, shared.CurrentProfile(), None, '12' * 32, link, io.StringIO())
        status = ('BENCH status serial=abcdef123456 nonce=0123abcd elf=' + '12' * 8 +
                  ' mhz=240 worker_core=0 worker_stack=65536 opt=engine-o3 storage_attempts=0 busy=1')
        with patch.object(shared.console, 'query', return_value=[status]):
            with self.assertRaisesRegex(ValueError, 'guard mismatch'):
                session.bind()
        link.write.assert_not_called()
        link.reset_input_buffer.assert_not_called()


if __name__ == '__main__':
    unittest.main()
