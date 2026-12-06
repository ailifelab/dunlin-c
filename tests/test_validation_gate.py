"""验证账本门禁的行为；临时资料仅写入 /tmp，不运行项目测试命令。"""

import contextlib
import copy
import hashlib
import importlib.util
import io
import json
from pathlib import Path
import tempfile
import unittest


SCRIPT = Path(__file__).resolve().parents[1] / "scripts" / "check_validation.py"
SPEC = importlib.util.spec_from_file_location("dunlin_validation_gate", SCRIPT)
gate = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(gate)


class ValidationGateTests(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix="dunlin-validation-", dir="/tmp")
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name).resolve()
        (self.root / "validation").mkdir()
        (self.root / "source.c").write_text("int answer(void) { return 42; }\n", encoding="utf-8")
        (self.root / "evidence.txt").write_text("Recorded successful run.\n", encoding="utf-8")
        self.check = {
            "id": "unit", "kind": "unit", "environment": "temporary fixture",
            "command": "recorded-only-command", "status": "pass",
            "observed_at": "2026-11-04T12:00:00+00:00", "exit_code": 0,
            "inputs": [self.artifact("source.c")],
            "evidence": [self.artifact("evidence.txt")],
        }
        self.document = {
            "schema_version": 1, "scope": "Gate fixture, not product validation",
            "requirements": [{"id": "core", "source": "test requirement",
                              "acceptance": "recorded behavior is supported by current evidence",
                              "implementation": ["source.c"], "checks": [self.check]}],
        }

    def artifact(self, path):
        return {"path": path, "sha256": hashlib.sha256((self.root / path).read_bytes()).hexdigest()}

    def run_gate(self, *options, raw=None, ledger="validation/requirements.json"):
        (self.root / ledger).write_text(json.dumps(self.document) if raw is None else raw, encoding="utf-8")
        output, errors = io.StringIO(), io.StringIO()
        with contextlib.redirect_stdout(output), contextlib.redirect_stderr(errors):
            code = gate.main(["--root", str(self.root), "--ledger", ledger, *options])
        self.assertNotIn("Traceback", errors.getvalue())
        return code, output.getvalue(), errors.getvalue()

    def mark(self, status):
        self.check.clear()
        self.check.update(id="unit", kind="unit", environment="fixture", command="not executed",
                          status=status, reason="Deliberately not a passing execution")

    def test_current_pass_is_ready_and_does_not_execute_command(self):
        sentinel = self.root / "must-not-exist"
        self.check["command"] = f"touch {sentinel}"
        code, output, _ = self.run_gate("--ready")
        self.assertEqual(code, 0)
        report = json.loads(output)
        self.assertEqual(report["metadata"], "PASS")
        self.assertTrue(report["recorded_scope_ready"])
        self.assertIn("not proven", report["limits"])
        self.assertFalse(sentinel.exists())

    def test_unverified_and_fail_are_valid_records_but_not_ready(self):
        for status in ("unverified", "fail"):
            with self.subTest(status=status):
                self.mark(status)
                self.assertEqual(self.run_gate()[0], 0)
                self.assertEqual(self.run_gate("--ready")[0], 1)

    def test_known_limitation_keeps_failure_and_requires_existing_document(self):
        self.mark("fail")
        row = self.document["requirements"][0]
        row.update(disposition="known_limitation", limitation_document="evidence.txt")
        self.assertEqual(self.run_gate()[0], 0)
        code, output, _ = self.run_gate("--ready")
        self.assertEqual(code, 1)
        self.assertEqual(json.loads(output)["blocked_requirements"], ["core"])
        for document in ("missing.md", "../escape.md"):
            with self.subTest(document=document):
                row["limitation_document"] = document
                self.assertEqual(self.run_gate()[0], 2)

    def test_known_limitation_cannot_relabel_pass_or_accept_unknown_disposition(self):
        row = self.document["requirements"][0]
        row.update(disposition="known_limitation", limitation_document="evidence.txt")
        self.assertEqual(self.run_gate()[0], 2)
        self.mark("fail")
        row["disposition"] = "accepted_pass"
        self.assertEqual(self.run_gate()[0], 2)
        row["disposition"] = "known_limitation"
        row.pop("limitation_document")
        self.assertEqual(self.run_gate()[0], 2)
        row.pop("disposition")
        row["limitation_document"] = "evidence.txt"
        self.assertEqual(self.run_gate()[0], 2)

    def test_known_limitation_still_rejects_malformed_check_records(self):
        row = self.document["requirements"][0]
        row.update(disposition="known_limitation", limitation_document="evidence.txt")
        for checks in (["invalid"], [None], [{}]):
            with self.subTest(checks=checks):
                row["checks"] = checks
                self.assertEqual(self.run_gate()[0], 2)

    def test_not_applicable_only_cannot_claim_validation(self):
        self.mark("not_applicable")
        self.assertEqual(self.run_gate()[0], 0)
        self.assertEqual(self.run_gate("--ready")[0], 1)

    def test_passing_check_and_justified_not_applicable_are_ready(self):
        self.document["requirements"][0]["checks"].append({
            "id": "hardware", "kind": "device", "environment": "none", "command": "none",
            "status": "not_applicable", "reason": "No device behavior in this requirement",
        })
        self.assertEqual(self.run_gate("--ready")[0], 0)

    def test_each_nonpassing_status_requires_a_reason(self):
        for status in ("fail", "unverified", "not_applicable"):
            with self.subTest(status=status):
                self.mark(status)
                self.check.pop("reason")
                self.assertEqual(self.run_gate()[0], 2)

    def test_missing_empty_and_unreadable_evidence_fail(self):
        original = copy.deepcopy(self.check["evidence"])
        for evidence in (None, [], [{"path": "absent.txt", "sha256": "0" * 64}]):
            with self.subTest(evidence=evidence):
                if evidence is None:
                    self.check.pop("evidence", None)
                else:
                    self.check["evidence"] = evidence
                self.assertEqual(self.run_gate()[0], 2)
        (self.root / "evidence.txt").write_bytes(b"")
        self.check["evidence"] = [self.artifact("evidence.txt")]
        self.assertEqual(self.run_gate()[0], 2)
        self.check["evidence"] = original

    def test_stale_source_hash_fails(self):
        (self.root / "source.c").write_text("int answer(void) { return 0; }\n", encoding="utf-8")
        code, _, errors = self.run_gate("--ready")
        self.assertEqual(code, 2)
        self.assertIn("SHA-256 mismatch", errors)

    def test_changed_evidence_hash_fails(self):
        (self.root / "evidence.txt").write_text("Edited claim\n", encoding="utf-8")
        self.assertEqual(self.run_gate()[0], 2)

    def test_failed_checks_can_preserve_historical_input_hashes(self):
        self.mark("fail")
        self.check["inputs"] = [{"path": "source.c", "sha256": "0" * 64}]
        self.assertEqual(self.run_gate()[0], 0)
        self.assertEqual(self.run_gate("--ready")[0], 1)

    def test_failed_evidence_tampering_is_rejected(self):
        evidence = copy.deepcopy(self.check["evidence"])
        self.mark("fail")
        self.check["evidence"] = evidence
        (self.root / "evidence.txt").write_text("Tampered failure log\n", encoding="utf-8")
        self.assertEqual(self.run_gate()[0], 2)

    def test_unverified_historical_inputs_do_not_become_a_current_pass(self):
        inputs = copy.deepcopy(self.check["inputs"])
        self.mark("unverified")
        self.check["inputs"] = inputs
        (self.root / "source.c").write_text("changed source\n", encoding="utf-8")
        self.assertEqual(self.run_gate()[0], 0)
        self.assertEqual(self.run_gate("--ready")[0], 1)
        self.check["inputs"][0]["path"] = "removed-historical-input.c"
        self.assertEqual(self.run_gate()[0], 0)

    def test_unselected_stale_pass_does_not_block_selected_readiness(self):
        other = copy.deepcopy(self.document["requirements"][0])
        other["id"] = "old"
        (self.root / "old.c").write_text("original\n", encoding="utf-8")
        other["implementation"] = ["old.c"]
        other["checks"][0]["inputs"] = [self.artifact("old.c")]
        self.document["requirements"].append(other)
        (self.root / "old.c").write_text("changed\n", encoding="utf-8")
        code, output, _ = self.run_gate("--ready", "--only", "core")
        self.assertEqual(code, 0)
        self.assertEqual(json.loads(output)["unselected_requirements"], ["old"])
        self.assertIn("their files are not verified", json.loads(output)["limits"])
        self.assertEqual(self.run_gate("--ready", "--only", "old")[0], 2)
        self.assertEqual(self.run_gate()[0], 2)

    def test_unselected_missing_files_are_skipped_but_structure_is_checked(self):
        other = copy.deepcopy(self.document["requirements"][0])
        other["id"] = "absent"
        other["implementation"] = ["missing-implementation.c"]
        other["checks"][0]["inputs"][0]["path"] = "missing-input.c"
        other["checks"][0]["evidence"][0]["path"] = "missing-evidence.txt"
        self.document["requirements"].append(other)
        self.assertEqual(self.run_gate("--ready", "--only", "core")[0], 0)
        other["checks"][0]["evidence"][0]["path"] = "../escape.txt"
        self.assertEqual(self.run_gate("--only", "core")[0], 2)
        other["checks"][0]["evidence"][0]["path"] = "missing-evidence.txt"
        other["checks"][0]["status"] = "typo"
        self.assertEqual(self.run_gate("--only", "core")[0], 2)

    def test_absolute_parent_directory_and_directory_paths_fail(self):
        for path in (str(self.root / "source.c"), "../outside.c", "validation"):
            with self.subTest(path=path):
                self.document["requirements"][0]["implementation"] = [path]
                self.assertEqual(self.run_gate()[0], 2)

    def test_input_and_evidence_escape_fail(self):
        for field in ("inputs", "evidence"):
            with self.subTest(field=field):
                original = self.check[field]
                self.check[field] = [{"path": "../outside", "sha256": "0" * 64}]
                self.assertEqual(self.run_gate()[0], 2)
                self.check[field] = original

    def test_symlink_escape_fails_but_internal_file_link_is_allowed(self):
        with tempfile.TemporaryDirectory(prefix="dunlin-outside-", dir="/tmp") as outside:
            external = Path(outside) / "external.c"
            external.write_text("external\n", encoding="utf-8")
            link = self.root / "link.c"
            link.symlink_to(external)
            self.document["requirements"][0]["implementation"] = ["link.c"]
            self.assertEqual(self.run_gate()[0], 2)
            link.unlink()
            link.symlink_to(self.root / "source.c")
            self.assertEqual(self.run_gate("--ready")[0], 0)

    def test_bad_json_duplicate_keys_and_unknown_schema_fail(self):
        for raw in ("{", '{"schema_version":1,"schema_version":1}', "NaN"):
            with self.subTest(raw=raw):
                self.assertEqual(self.run_gate(raw=raw)[0], 2)
        for version in (2, True, "1"):
            with self.subTest(version=version):
                self.document["schema_version"] = version
                self.assertEqual(self.run_gate()[0], 2)

    def test_duplicate_requirement_and_check_ids_fail(self):
        rows = self.document["requirements"]
        rows.append(copy.deepcopy(rows[0]))
        self.assertEqual(self.run_gate()[0], 2)
        rows.pop()
        rows[0]["checks"].append(copy.deepcopy(self.check))
        self.assertEqual(self.run_gate()[0], 2)

    def test_empty_ledger_and_empty_required_fields_fail(self):
        original = copy.deepcopy(self.document)
        self.document["requirements"] = []
        self.assertEqual(self.run_gate()[0], 2)
        for field in ("id", "source", "acceptance", "implementation", "checks"):
            with self.subTest(field=field):
                self.document = copy.deepcopy(original)
                self.document["requirements"][0][field] = [] if field in ("implementation", "checks") else " "
                self.assertEqual(self.run_gate()[0], 2)

    def test_selection_is_explicit_repeatable_and_cannot_hide_unknown_ids(self):
        other = copy.deepcopy(self.document["requirements"][0])
        other["id"] = "later"
        other["checks"][0].update(status="unverified", reason="not run")
        self.document["requirements"].append(other)
        self.assertEqual(self.run_gate("--ready")[0], 1)
        self.assertEqual(self.run_gate("--ready", "--only", "core")[0], 0)
        self.assertEqual(self.run_gate("--ready", "--only", "core", "--only", "later")[0], 1)
        self.assertEqual(self.run_gate("--only", "unknown")[0], 2)
        self.assertEqual(self.run_gate("--only", "")[0], 2)
        self.run_gate()
        with self.assertRaises(gate.ValidationError):
            gate.inspect_ledger(self.root, "validation/requirements.json", [])

    def test_timestamp_exit_code_hash_and_unknown_fields_are_strict(self):
        original = copy.deepcopy(self.check)
        invalid = (("observed_at", "2026-11-04"), ("observed_at", "2026-11-04T12:00:00"),
                   ("exit_code", True), ("exit_code", 1), ("status", "passed"),
                   ("inputs", [{"path": "source.c", "sha256": "not-a-hash"}]),
                   ("unexpected", "typo"))
        for field, value in invalid:
            with self.subTest(field=field, value=value):
                self.check.clear()
                self.check.update(copy.deepcopy(original))
                self.check[field] = value
                self.assertEqual(self.run_gate()[0], 2)

    def test_ledger_path_is_relative_to_root_and_read_errors_are_clean(self):
        self.assertEqual(self.run_gate(ledger="alternate.json")[0], 0)
        errors = io.StringIO()
        with contextlib.redirect_stderr(errors):
            result = gate.main(["--root", str(self.root), "--ledger", "missing.json"])
        self.assertEqual(result, 2)
        self.assertNotIn("Traceback", errors.getvalue())


if __name__ == "__main__":
    unittest.main()
