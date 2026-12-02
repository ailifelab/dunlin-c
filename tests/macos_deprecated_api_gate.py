"""Regression checks for the active macOS deprecated API source gate."""

from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

SCRIPTS = Path(__file__).resolve().parents[1] / "scripts"
GATE = "check-macos-deprecated-apis"


class DeprecatedApiGateTests(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory(prefix="dunlin-api-gate-")
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        (self.root / "scripts").mkdir()
        (self.root / "desktop").mkdir()
        for suffix in (".sh", ".c"):
            shutil.copyfile(SCRIPTS / (GATE + suffix), self.root / "scripts" / (GATE + suffix))

    def scan(self):
        return subprocess.run(["/bin/sh", self.root / "scripts" / (GATE + ".sh")],
                              text=True, capture_output=True, check=False)

    def test_clean_source_passes(self):
        (self.root / "desktop/clean.c").write_text("int main(void) { return 0; }\n", encoding="utf-8")
        (self.root / "desktop/ignored.txt").write_text("sandbox-exec\n", encoding="utf-8")
        (self.root / "desktop/binary.c").write_bytes(b"sandbox_init\n\xff")
        (self.root / "desktop/checker.c").symlink_to("../scripts/" + GATE + ".c")
        result = self.scan()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stdout, "PASS: no retired macOS isolation APIs in active sources\n")

    def test_retired_isolation_symbols_fail(self):
        for token in ("sandbox_init", "sandbox-exec"):
            with self.subTest(token=token):
                source = self.root / "desktop/retired.c"
                source.write_text(f"/* {token} */\n", encoding="utf-8")
                result = self.scan()
                self.assertEqual(result.returncode, 1, result.stderr)
                self.assertEqual(result.stderr.splitlines(), [
                    "retired macOS isolation API found:", f"desktop/retired.c:1:/* {token} */",
                ])

    def test_retired_api_in_c_include_fragment_fails(self):
        source = self.root / "desktop/write scope.inc"
        source.write_bytes("/* 夹具 */\r\n无匹配\u2028\u3000sandbox_init(profile, 0, &error);\t\n".encode())
        result = self.scan()
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertEqual(result.stderr.splitlines(), [
            "retired macOS isolation API found:",
            "desktop/write scope.inc:3:sandbox_init(profile, 0, &error);",
        ])


if __name__ == "__main__":
    unittest.main()
