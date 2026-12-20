from __future__ import annotations

import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import Mock

from tools.dev.checks import run_tools_check, run_tools_static_checks


class StaticCheckTests(unittest.TestCase):
    def test_tools_default_is_static_and_aggregate_requires_explicit_selection(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            runner = Mock()
            run_tools_static_checks(SimpleNamespace(root=root), runner)
            commands = [call.args[0] for call in runner.run.call_args_list]
            self.assertEqual(len(commands), 2)
            self.assertIn('compileall', commands[0])
            self.assertEqual(commands[1], ['git', 'diff', '--check'])
            runner.reset_mock()
            run_tools_check(SimpleNamespace(root=root), runner)
            self.assertEqual([call.args[0] for call in runner.run.call_args_list], commands)
            runner.reset_mock()
            run_tools_check(SimpleNamespace(root=root), runner, include_tests=True)
            self.assertEqual([call.args[0] for call in runner.run.call_args_list][:-1], commands)
            self.assertIn('unittest', runner.run.call_args.args[0])
