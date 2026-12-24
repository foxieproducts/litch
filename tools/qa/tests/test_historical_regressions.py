"""Qualification must reject absent bodies and broken provenance, not just exits."""
import importlib.util
import json
from pathlib import Path
import tempfile
import unittest
from unittest import mock

MODULE = Path(__file__).resolve().parents[1] / "historical_regressions.py"
spec = importlib.util.spec_from_file_location("historical_regressions", MODULE)
history = importlib.util.module_from_spec(spec)
spec.loader.exec_module(history)


class ExecutionEvidenceTests(unittest.TestCase):
    def test_oracles_share_engine_directory_but_keep_separate_libraries_and_hashes(self):
        with tempfile.TemporaryDirectory() as directory:
            calls = []

            def bridge(engine, target, source):
                calls.append((engine, target, source))
                library = target / (source.stem + ".so")
                library.write_bytes(source.stem.encode())
                return library

            receipt = {}
            with mock.patch.object(history.os, "dup2"):
                oracles = history.build_oracles(
                    ["duck", "classic", "duck"], Path(directory), bridge,
                    {"classic": lambda path: path, "duck": lambda path: path}, receipt)
            self.assertEqual(len(calls), 2)
            self.assertEqual(calls[0][:2], calls[1][:2])
            self.assertNotEqual(oracles["classic"], oracles["duck"])
            for kind, library in oracles.items():
                self.assertEqual(receipt[kind + "_bridge_sha256"],
                                 history.hashlib.sha256(library.read_bytes()).hexdigest())

    def test_single_oracle_and_build_failure(self):
        with tempfile.TemporaryDirectory() as directory:
            work = Path(directory)
            receipt = {}
            with mock.patch.object(history.os, "dup2"):
                with self.assertRaisesRegex(RuntimeError, "link failed"):
                    history.build_oracles(["duck"], work, mock.Mock(
                        side_effect=RuntimeError("link failed")), {"duck": lambda path: path}, receipt)
            self.assertEqual(receipt, {})
        with tempfile.TemporaryDirectory() as directory:
            builder = mock.Mock()
            self.assertEqual(history.build_oracles([], Path(directory), builder, {}, {}), {})
            builder.assert_not_called()

    def test_result_documents_do_not_change_corpus_identity(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            for filename in (*history.FRAGMENTS, "catalog.json"):
                (root / filename).write_text("{}")
            before = history.corpus_digest(root)
            (root / "qualification.json").write_text('{"result": "passed"}')
            (root / "coverage.json").write_text('{"coverage": []}')
            self.assertEqual(before, history.corpus_digest(root))
            (root / "catalog.json").write_text('{"cases": []}')
            self.assertNotEqual(before, history.corpus_digest(root))

    def test_exit_zero_without_execution_is_not_success(self):
        self.assertFalse(history.native_result("[ALL_NATIVE] ok\n", "test_target", 0))

    def test_wrong_filter_or_duplicate_execution_cannot_satisfy_requirement(self):
        output = ("[ALL_NATIVE] begin test_target\n"
                  "[ALL_NATIVE] suite test_target elapsed_ms=17 rc=0\n[ALL_NATIVE] ok\n")
        self.assertTrue(history.native_result(output, "test_target", 0))
        self.assertFalse(history.native_result(output, "test_other", 0))
        self.assertFalse(history.native_result(output + output, "test_target", 0))
        self.assertFalse(history.native_result(output, "test_target", 1))
        self.assertFalse(history.native_result(output.replace("rc=0", "rc=1"), "test_target", 0))

    def test_broken_provenance_is_fatal(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            for filename in history.FRAGMENTS:
                (root / filename).write_text(json.dumps({"sources": [], "issues": []}))
            (root / history.FRAGMENTS[0]).write_text(json.dumps({"sources": [], "issues": [
                {"id": "A", "classification": "exact", "source_ids": ["missing"]}]}))
            (root / "catalog.json").write_text('{"cases": []}')
            with self.assertRaisesRegex(ValueError, "missing provenance"):
                history.load_corpus(root)

    def test_unknown_mapping_is_fatal(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            for filename in history.FRAGMENTS:
                (root / filename).write_text(json.dumps({"sources": [], "issues": []}))
            (root / "catalog.json").write_text(json.dumps({"cases": [
                {"id": "RULE", "issue_ids": ["not-a-record"], "kind": "classic"}]}))
            with self.assertRaisesRegex(ValueError, "unknown issue"):
                history.load_corpus(root)


if __name__ == "__main__":
    unittest.main()
