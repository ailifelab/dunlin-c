"""账号目录只连接原生模拟传输，验证旧登录仍可用且终端不外泄远端文本。"""
from pathlib import Path
import os
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
from cli_desktop_accounts import Case, fixture, kinds

root = Path(__file__).resolve().parents[1] / ".tmp/q22-secrets"
assert Path(fixture) == root / "bin/dunlin-accounts-fixture"
assert Path(os.environ["TMPDIR"]).resolve() == root / "tmp"
probe = subprocess.check_output([fixture, "help"], env=dict(os.environ, Q21_ACCOUNTS_PROBE="1"), timeout=6)
assert probe == b"isolated official account fixture v1\n"
for kind in kinds:
    with tempfile.TemporaryDirectory(prefix="dl-accounts-") as base:
        test = Case(Path(base))
        test.seed(kind)
        test.perform("connect", kind, effects="w")
        original = test.registry()
        assert test.available(kind)["connected"]
        for fault, hint in [("catalog-down", "401"), ("catalog-403", "permission"),
                            ("catalog-429", "429"), ("catalog-503", "retry")]:
            text = test.perform("models", kind, fault=fault, code=1, effects="g")["text"]
            assert hint in text and "retained" in text and "sign in again" not in text, (kind, fault, text)
            assert test.registry() == original and test.available(kind)["connected"]
        assert test.perform("models", kind, effects="g")["models"] and test.registry() == original
        assert "unlock" in test.available(kind, code=1, fault="locked")["text"]
        assert test.available(kind)["connected"] and test.registry() == original
        print("PASS", kind, "401/403/429/503/locked, same session and saved references after recovery")
