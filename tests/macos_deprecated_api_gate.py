"""Regression checks for the active macOS deprecated API source gate."""

from pathlib import Path
import tempfile
import sys
import unittest
import importlib.util

MODULE = Path(__file__).resolve().parents[1] / "scripts/check-macos-deprecated-apis.py"
SPEC = importlib.util.spec_from_file_location("macos_deprecated_api_gate", MODULE)
CHECK = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(CHECK)
scan = CHECK.scan


class DeprecatedApiGateTests(unittest.TestCase):
    def test_clean_source_passes(self):
        with tempfile.TemporaryDirectory(prefix="dunlin-api-gate-") as temporary:
            root = Path(temporary)
            source = root / "clean.c"
            source.write_text("int main(void) { return 0; }\n", encoding="utf-8")
            self.assertEqual(scan((root,)), [])

    def test_retired_isolation_symbols_fail(self):
        for token in ("sandbox_init", "sandbox-exec"):
            with self.subTest(token=token), tempfile.TemporaryDirectory(
                    prefix="dunlin-api-gate-") as temporary:
                root = Path(temporary)
                source = root / "retired.c"
                source.write_text(f"/* {token} */\n", encoding="utf-8")
                self.assertEqual(len(scan((root,))), 1)

    def test_retired_api_in_c_include_fragment_fails(self):
        with tempfile.TemporaryDirectory(prefix="dunlin-api-gate-") as temporary:
            root = Path(temporary)
            source = root / "write_scope.inc"
            source.write_text("sandbox_init(profile, 0, &error);\n", encoding="utf-8")
            self.assertEqual(scan((root,)), [
                f"{source}:1:sandbox_init(profile, 0, &error);",
            ])


if __name__ == "__main__":
    unittest.main()
