"""验证发行装配的拒绝和回滚路径。只用临时普通文件，不签名、不查询钥匙串。"""
import json
import os
from pathlib import Path
import plistlib
import runpy
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

SCRIPTS = Path(__file__).resolve().parents[1] / "scripts"
sys.path.insert(0, str(SCRIPTS))
from macos_release_components import collect_components, sha, verified_asset_files, verify_broker

stage = runpy.run_path(str(SCRIPTS / "stage-macos-release.py"))
check = stage["check_destination"]


class ReleaseBoundary(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name).resolve()
        self.nested = self.root / "previous-command"
        self.entry = self.root / "launcher"

    def test_debug_or_unsigned_cannot_enter(self):
        env = dict(CONFIGURATION="Release", CODE_SIGNING_ALLOWED="YES",
                   PRODUCT_BUNDLE_IDENTIFIER="org.dunlin.desktop", CODE_SIGN_INJECT_BASE_ENTITLEMENTS="NO",
                   EXPANDED_CODE_SIGN_IDENTITY_NAME="Developer ID Application: Fixture",
                   EXPANDED_CODE_SIGN_IDENTITY="1" * 40, DEVELOPMENT_TEAM="TESTTEAM01", OTHER_CODE_SIGN_FLAGS="--timestamp")
        for changes in ({"CONFIGURATION": "Debug"}, {"CODE_SIGNING_ALLOWED": "NO"},
                        {"EXPANDED_CODE_SIGN_IDENTITY": "-"}, {"CODE_SIGN_INJECT_BASE_ENTITLEMENTS": "YES"},
                        {"OTHER_CODE_SIGN_FLAGS": "--timestamp=none"}, {}):
            with self.subTest(changes=changes), patch.dict(os.environ, {**env, **changes}, clear=True), \
                    patch("subprocess.run", side_effect=AssertionError("不应启动签名")), self.assertRaises(ValueError):
                stage["stage_release"]("check", self.entry, self.root)

    def test_reject_alias_and_hardlink(self):
        source = self.root / "source"
        source.write_text("original")
        self.entry.symlink_to(source)
        with self.assertRaises(ValueError):
            check(self.nested, self.entry, "TESTTEAM01")
        self.entry.unlink()
        os.link(source, self.entry)
        with self.assertRaises(ValueError):
            check(self.nested, self.entry, "TESTTEAM01")
        self.entry.unlink()
        self.nested.symlink_to(self.root / "missing")
        with self.assertRaises(ValueError):
            check(self.nested, self.entry, "TESTTEAM01")
        self.assertEqual(source.read_text(), "original")

    def test_reject_foreign_command_and_unexpected_files(self):
        contents = self.nested / "Contents"
        for name in ("MacOS/dunlin", "embedded.provisionprofile", "_CodeSignature/CodeResources"):
            path = contents / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text("fixture")
        info = dict(CFBundleIdentifier="org.dunlin.command", CFBundleExecutable="dunlin")
        (contents / "Info.plist").write_bytes(plistlib.dumps(info))
        with self.assertRaisesRegex(ValueError, "其他来源"):
            check(self.nested, self.entry, "TESTTEAM01")
        info["DunlinDistributionCommand"] = True
        (contents / "Info.plist").write_bytes(plistlib.dumps(info))
        with patch("subprocess.run", side_effect=subprocess.CalledProcessError(1, "codesign")) as verify, \
                self.assertRaises(subprocess.CalledProcessError):
            check(self.nested, self.entry, "TESTTEAM01")
        self.assertIn('leaf[subject.OU] = "TESTTEAM01"', verify.call_args.args[0][3])
        (contents / "untracked").write_text("keep")
        with self.assertRaisesRegex(ValueError, "标准发行组件"):
            check(self.nested, self.entry, "TESTTEAM01")
        self.assertEqual((contents / "untracked").read_text(), "keep")

    def test_restore_previous_on_publish_failure(self):
        folder = self.root / "temporary"
        folder.mkdir()
        self.nested.mkdir()
        (self.nested / "old").write_text("retain")
        bundle = folder / "new"
        bundle.mkdir()
        self.entry.write_text("old launcher")
        with self.assertRaises(OSError):
            stage["publish"](folder, bundle, folder / "missing-launcher", self.nested, self.entry)
        self.assertEqual((self.nested / "old").read_text(), "retain")
        self.assertEqual(self.entry.read_text(), "old launcher")
        self.assertTrue(bundle.is_dir())

    def test_extension_manifest_complete_and_valid(self):
        asset = self.root / "data"
        asset.write_text("expected")
        manifest = {"protocol": "dunlin.dsh.assets", "files": [{"path": "data", "sha256": sha(asset)}]}
        (self.root / "assets.json").write_text(json.dumps(manifest))
        self.assertEqual(list(verified_asset_files(self.root, manifest)), ["data"])
        manifest["files"].append(manifest["files"][0])
        with self.assertRaises(ValueError):
            verified_asset_files(self.root, manifest)
        manifest["files"].pop()
        extra = self.root / "extra"
        extra.write_text("unmanaged")
        with self.assertRaises(ValueError):
            verified_asset_files(self.root, manifest)
        extra.unlink()
        asset.write_text("modified")
        with self.assertRaises(ValueError):
            verified_asset_files(self.root, manifest)

    def test_no_unlisted_native_code_or_missing_assets(self):
        with self.assertRaisesRegex(ValueError, "缺少"):
            collect_components(self.root, "main", {}, None, {}, xcode=True)
        (self.root / "unexpected").write_bytes(bytes.fromhex("cffaedfe"))
        with patch("subprocess.run", side_effect=AssertionError("未知代码不能重签")), \
                self.assertRaisesRegex(ValueError, "explicit signing policy"):
            collect_components(self.root, "main", {}, None, {}, xcode=True)

    def test_broker_cannot_gain_capabilities(self):
        with patch("subprocess.run"), patch("subprocess.check_output", return_value=plistlib.dumps({"extra": True})), \
                self.assertRaises(ValueError):
            verify_broker(self.entry, "ssh-broker")


if __name__ == "__main__":
    unittest.main()
