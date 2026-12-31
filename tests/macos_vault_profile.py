"""Verify the profile preflight without using an account or Keychain items."""
import copy
from contextlib import redirect_stderr
from datetime import datetime, timedelta, timezone
import hashlib
from io import StringIO
import os
from pathlib import Path
import plistlib
import runpy
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))
from macos_vault_profile import (APP_ENTITLEMENT, APP_ID, COMMAND_APP_ID, GROUP_ENTITLEMENT,
                                 TEAM_ENTITLEMENT, VAULT_SUFFIX, claimed_vault_entitlements,
                                 development_command_entitlements)


class VaultProfileTest(unittest.TestCase):
    def setUp(self):
        self.team = "ABC123DE45"
        self.app = f"{self.team}.{APP_ID}"
        self.group = f"{self.team}.{VAULT_SUFFIX}"
        self.now = datetime(2026, 11, 24, tzinfo=timezone.utc)
        certificate = b"synthetic certificate bytes"
        self.certificate = hashlib.sha1(certificate).hexdigest().upper()
        self.profile = {
            "Platform": ["OSX"],
            "ProvisionsAllDevices": True,
            "CreationDate": self.now - timedelta(days=1),
            "ExpirationDate": self.now + timedelta(days=1),
            "TeamIdentifier": [self.team],
            "DeveloperCertificates": [certificate],
            "Entitlements": {
                APP_ENTITLEMENT: self.app,
                TEAM_ENTITLEMENT: self.team,
                GROUP_ENTITLEMENT: [f"{self.team}.*", "unrelated.group"],
            },
        }

    def development(self):
        profile = copy.deepcopy(self.profile)
        del profile["ProvisionsAllDevices"]
        profile["ProvisionedDevices"] = ["fixture-device"]
        profile["ApplicationIdentifierPrefix"] = [self.team]
        profile["Entitlements"].update({
            APP_ENTITLEMENT: f"{self.team}.*",
            "com.apple.security.get-task-allow": True,
        })
        return profile

    def test_development_command_claims_exact_identity_and_group(self):
        own_id = f"{self.team}.{COMMAND_APP_ID}"
        for identifier in (own_id, f"{self.team}.*"):
            for grant in (self.group, f"{self.team}.*"):
                with self.subTest(identifier=identifier, grant=grant):
                    profile = self.development()
                    profile["Entitlements"][APP_ENTITLEMENT] = identifier
                    profile["Entitlements"][GROUP_ENTITLEMENT] = [grant, "unrelated.group"]
                    self.assertEqual(development_command_entitlements(
                        profile, self.team, self.certificate, self.now),
                        {APP_ENTITLEMENT: own_id, TEAM_ENTITLEMENT: self.team,
                         GROUP_ENTITLEMENT: [self.group]})
                    with self.assertRaises(ValueError):
                        claimed_vault_entitlements(profile, self.team, self.certificate,
                                                   self.now, COMMAND_APP_ID)

    def test_development_command_matches_supplied_device(self):
        profile = self.development()
        own = development_command_entitlements(profile, self.team, self.certificate, self.now, "FIXTURE-device")
        self.assertEqual(own[GROUP_ENTITLEMENT], [self.group])
        with self.assertRaisesRegex(ValueError, "DUNLIN_COMMAND_DEVELOPMENT_PROFILE"):
            development_command_entitlements(profile, self.team, self.certificate, self.now, "other-device")

    def test_development_command_rejects_mismatched_profile(self):
        for key, value in (
            ("ProvisionsAllDevices", True), ("ProvisionedDevices", []),
            ("ProvisionedDevices", [""]), ("ProvisionedDevices", "any"),
            ("ApplicationIdentifierPrefix", ["OTHERTEAM1"]),
            ("TeamIdentifier", ["OTHERTEAM1"]), ("DeveloperCertificates", [b"other"]),
            ("Platform", ["iOS"]), ("ExpirationDate", self.now),
            ("CreationDate", self.now + timedelta(seconds=1)), ("Entitlements", None),
        ):
            with self.subTest(key=key, value=value):
                profile = self.development()
                profile[key] = value
                with self.assertRaises(ValueError):
                    development_command_entitlements(profile, self.team, self.certificate, self.now)

    def test_development_command_rejects_unrelated_grants(self):
        for key, value in (
            (APP_ENTITLEMENT, self.app), (APP_ENTITLEMENT, f"{self.team}.org.dunlin.*"),
            (APP_ENTITLEMENT, "OTHERTEAM1.*"), (APP_ENTITLEMENT, "*"),
            (TEAM_ENTITLEMENT, "OTHERTEAM1"), (GROUP_ENTITLEMENT, ["*"]),
            (GROUP_ENTITLEMENT, [self.app]), (GROUP_ENTITLEMENT, ["OTHERTEAM1.*"]),
        ):
            with self.subTest(key=key, value=value):
                profile = self.development()
                profile["Entitlements"][key] = value
                with self.assertRaises(ValueError):
                    development_command_entitlements(profile, self.team, self.certificate, self.now)

    def test_only_private_group_is_claimed(self):
        for grant in (self.group, f"{self.team}.*"):
            with self.subTest(grant=grant):
                self.profile["Entitlements"][GROUP_ENTITLEMENT] = [grant, "unrelated.group"]
                self.assertEqual(claimed_vault_entitlements(self.profile, self.team, self.certificate, self.now),
                                 {APP_ENTITLEMENT: self.app, TEAM_ENTITLEMENT: self.team,
                                  GROUP_ENTITLEMENT: [self.group]})

    def test_distribution_requirements(self):
        for key, value in (
            ("Platform", ["iOS"]),
            ("ProvisionsAllDevices", False),
            ("CreationDate", self.now + timedelta(seconds=1)),
            ("ExpirationDate", self.now),
            ("TeamIdentifier", ["OTHERTEAM1"]),
            ("DeveloperCertificates", [b"wrong certificate"]),
        ):
            with self.subTest(key=key):
                profile = copy.deepcopy(self.profile)
                profile[key] = value
                with self.assertRaises(ValueError):
                    claimed_vault_entitlements(profile, self.team, self.certificate, self.now)

    def test_command_requires_its_own_application_identity(self):
        with self.assertRaises(ValueError):
            claimed_vault_entitlements(self.profile, self.team, self.certificate, self.now, COMMAND_APP_ID)
        command = f"{self.team}.{COMMAND_APP_ID}"
        self.profile["Entitlements"][APP_ENTITLEMENT] = command
        with self.assertRaises(ValueError):
            claimed_vault_entitlements(self.profile, self.team, self.certificate, self.now)
        self.assertEqual(
            claimed_vault_entitlements(self.profile, self.team, self.certificate, self.now, COMMAND_APP_ID),
            {APP_ENTITLEMENT: command, TEAM_ENTITLEMENT: self.team, GROUP_ENTITLEMENT: [self.group]},
        )

    @unittest.skipUnless(sys.platform == "darwin", "native packaging entry point")
    def test_preview_rejects_profiles_for_the_other_bundle(self):
        script = ROOT / "scripts/sign-macos-preview.py"
        identity = f'  1) {self.certificate} "Developer ID Application: Fixture ({self.team})"\n'
        for slot, expected in enumerate((APP_ID, COMMAND_APP_ID)):
            with self.subTest(slot=expected), tempfile.TemporaryDirectory(
                    prefix="dual-profile-", dir=ROOT / "build") as directory:
                root = Path(directory)
                app = root / "Copilot.app"
                entry = app / "Contents/MacOS/dunlin"
                entry.parent.mkdir(parents=True)
                entry.write_bytes(b"Command fixture")
                (app / "Contents/Info.plist").write_bytes(plistlib.dumps({
                    "CFBundleIdentifier": APP_ID, "CFBundleExecutable": "Copilot",
                }))
                original = {file: file.read_bytes() for file in app.rglob("*") if file.is_file()}
                report = ROOT / "reports" / (root.name + ".json")
                arguments = [str(script), str(app), "--report", str(report)]
                decoded = {}
                now = datetime.now(timezone.utc)
                for index, (flag, app_id) in enumerate(zip(
                        ("--vault-profile", "--command-vault-profile"), (APP_ID, COMMAND_APP_ID))):
                    profile = copy.deepcopy(self.profile)
                    claimed = (COMMAND_APP_ID, APP_ID)[index] if index == slot else app_id
                    profile["Entitlements"][APP_ENTITLEMENT] = f"{self.team}.{claimed}"
                    profile["CreationDate"] = now - timedelta(days=1)
                    profile["ExpirationDate"] = now + timedelta(days=1)
                    source = root / app_id
                    content = app_id.encode()
                    source.write_bytes(content)
                    decoded[content] = plistlib.dumps(profile)
                    arguments.extend((flag, str(source)))

                def decode(command, *, input, **kwargs):
                    self.assertEqual(command, ["/usr/bin/security", "cms", "-D"])
                    return subprocess.CompletedProcess(command, 0, stdout=decoded[input])

                diagnostics = StringIO()
                with patch.object(sys, "argv", arguments), redirect_stderr(diagnostics), \
                     patch("subprocess.check_output", side_effect=["", identity]), \
                     patch("subprocess.run", side_effect=decode) as cms:
                    with self.assertRaises(SystemExit) as failure:
                        runpy.run_path(str(script), run_name="__main__")
                self.assertEqual(failure.exception.code, 2)
                self.assertIn(f"exact application identity {expected}", diagnostics.getvalue())
                self.assertEqual(cms.call_count, slot + 1)
                self.assertEqual(original, {file: file.read_bytes() for file in app.rglob("*")
                                            if file.is_file()})
                self.assertFalse(report.exists())

    @unittest.skipUnless(sys.platform == "darwin", "native packaging entry point")
    def test_preview_rejects_invalid_command_before_signing(self):
        script = ROOT / "scripts/sign-macos-preview.py"
        for layout in ("dangling", "directory", "hardlink", "parent-alias"):
            with self.subTest(layout=layout), tempfile.TemporaryDirectory(
                    prefix="command-layout-", dir=ROOT / "build") as path:
                root = Path(path)
                app = root / "Copilot.app"
                contents = app / "Contents"
                contents.mkdir(parents=True)
                (contents / "Info.plist").write_bytes(plistlib.dumps({
                    "CFBundleIdentifier": APP_ID, "CFBundleExecutable": "Copilot",
                }))
                macos = contents / "MacOS"
                if layout == "parent-alias":
                    (contents / "Executables").mkdir()
                    macos.symlink_to("Executables", target_is_directory=True)
                    (macos / "dunlin").touch()
                else:
                    macos.mkdir()
                    entry = macos / "dunlin"
                    if layout == "dangling":
                        entry.symlink_to("missing")
                    elif layout == "directory":
                        entry.mkdir()
                    else:
                        (root / "shared").touch()
                        os.link(root / "shared", entry)
                report = ROOT / "reports" / (root.name + ".json")
                diagnostics = StringIO()
                with patch.object(sys, "argv", [str(script), str(app), "--report", str(report)]), \
                     redirect_stderr(diagnostics), patch(
                         "subprocess.check_output", side_effect=AssertionError("preflight invoked a tool")
                     ) as tool:
                    with self.assertRaises(SystemExit) as failure:
                        runpy.run_path(str(script), run_name="__main__")
                self.assertEqual(failure.exception.code, 2)
                self.assertIn("invalid embedded Command path", diagnostics.getvalue())
                tool.assert_not_called()
                self.assertFalse(report.exists())

    @unittest.skipUnless(sys.platform == "darwin", "native packaging entry point")
    def test_command_packager_refuses_copilot_profile_before_building(self):
        script = ROOT / "scripts/build-macos-command-app.py"
        with tempfile.TemporaryDirectory(prefix="command-profile-test-", dir=ROOT / "build") as path:
            root = Path(path)
            output = root / "Command.app"
            (root / "libdunlin-desktop.a").touch()
            profile = root / "copilot.provisionprofile"
            profile.write_bytes(b"synthetic CMS")
            identity = f'  1) {self.certificate} "Developer ID Application: Fixture ({self.team})"\n'
            arguments = [str(script), str(output), "--identity", self.certificate,
                         "--desktop-sdk", path, "--vault-profile", str(profile)]
            diagnostics = StringIO()
            fixture = copy.deepcopy(self.profile)
            now = datetime.now(timezone.utc)
            fixture["CreationDate"] = now - timedelta(days=1)
            fixture["ExpirationDate"] = now + timedelta(days=1)
            decode = subprocess.CompletedProcess(
                args=["/usr/bin/security", "cms", "-D"], returncode=0,
                stdout=plistlib.dumps(fixture),
            )
            with patch.object(sys, "argv", arguments), redirect_stderr(diagnostics), \
                 patch("platform.machine", return_value="arm64"), \
                 patch("subprocess.check_output", return_value=identity), \
                 patch("subprocess.run", return_value=decode) as cms:
                with self.assertRaises(SystemExit) as failure:
                    runpy.run_path(str(script), run_name="__main__")
            self.assertEqual(failure.exception.code, 2)
            self.assertIn(f"exact application identity {COMMAND_APP_ID}", diagnostics.getvalue())
            cms.assert_called_once()
            self.assertEqual(cms.call_args.args[0], ["/usr/bin/security", "cms", "-D"])
            self.assertFalse(output.exists())

    @unittest.skipUnless(sys.platform == "darwin", "native signing entry point")
    def test_existing_nested_command_is_refused_before_identity_lookup(self):
        script = ROOT / "scripts/sign-macos-preview.py"
        for layout in ("bundle", "dangling", "parent-alias"):
            with self.subTest(layout=layout), tempfile.TemporaryDirectory(
                    prefix="nested-command-profile-", dir=ROOT / "build") as directory:
                root = Path(directory)
                app = root / "Copilot.app"
                contents = app / "Contents"
                helpers = contents / "Helpers"
                helpers.mkdir(parents=True)
                entry = contents / "MacOS/dunlin"
                entry.parent.mkdir()
                entry.write_bytes(b"Command fixture")
                (contents / "Info.plist").write_bytes(plistlib.dumps({
                    "CFBundleIdentifier": APP_ID, "CFBundleExecutable": "Copilot",
                }))
                nested = helpers / "Dunlin Command.app"
                profile = nested / "Contents/embedded.provisionprofile"
                if layout == "bundle":
                    profile.parent.mkdir(parents=True)
                    profile.write_bytes(b"stale Command profile")
                elif layout == "dangling":
                    nested.symlink_to("missing-command")
                else:
                    helpers.rename(contents / "OtherHelpers")
                    helpers.symlink_to("OtherHelpers", target_is_directory=True)
                report = ROOT / "reports" / (root.name + ".json")
                for profiles in ([], ["--vault-profile", str(root / "copilot.cms"),
                                      "--command-vault-profile", str(root / "command.cms")]):
                    with self.subTest(profiles=bool(profiles)):
                        args = [str(script), str(app), "--report", str(report), *profiles]
                        diagnostics = StringIO()
                        with patch.object(sys, "argv", args), redirect_stderr(diagnostics), \
                             patch("subprocess.check_output",
                                   side_effect=AssertionError("preflight invoked signing tools")) as tool:
                            with self.assertRaises(SystemExit) as failure:
                                runpy.run_path(str(script), run_name="__main__")
                        self.assertEqual(failure.exception.code, 2)
                        self.assertIn("clean nested Command destination", diagnostics.getvalue())
                        tool.assert_not_called()
                        self.assertFalse(report.exists())
                        self.assertEqual(entry.read_bytes(), b"Command fixture")
                        if layout == "bundle":
                            self.assertEqual(profile.read_bytes(), b"stale Command profile")
                        else:
                            self.assertTrue((nested if layout == "dangling" else helpers).is_symlink())

    @unittest.skipUnless(sys.platform == "darwin", "native signing entry point")
    def test_existing_profile_is_refused_even_without_replacement(self):
        build = ROOT / "build"
        build.mkdir(exist_ok=True)
        script = ROOT / "scripts/sign-macos-preview.py"
        with tempfile.TemporaryDirectory(prefix="vault-profile-test-", dir=build) as path:
            app = Path(path) / "Test.app"
            contents = app / "Contents"
            contents.mkdir(parents=True)
            (contents / "Info.plist").write_bytes(plistlib.dumps({
                "CFBundleIdentifier": APP_ID, "CFBundleExecutable": "fixture",
            }))
            profile = contents / "embedded.provisionprofile"
            report = ROOT / "reports" / (Path(path).name + ".json")
            for dangling in (False, True):
                for replacement in (False, True):
                    with self.subTest(dangling=dangling, replacement=replacement):
                        if dangling:
                            profile.symlink_to("missing-profile")
                        else:
                            profile.write_bytes(b"existing profile")
                        arguments = [str(script), str(app), "--report", str(report)]
                        if replacement:
                            arguments += ["--vault-profile", str(Path(path) / "new-profile")]
                        diagnostics = StringIO()
                        try:
                            with patch.object(sys, "argv", arguments), redirect_stderr(diagnostics), \
                                 patch("subprocess.check_output",
                                       side_effect=AssertionError("preflight invoked signing tools")):
                                with self.assertRaises(SystemExit) as failure:
                                    runpy.run_path(str(script), run_name="__main__")
                            self.assertEqual(failure.exception.code, 2)
                            self.assertIn("clean app without an embedded profile", diagnostics.getvalue())
                            self.assertEqual(profile.is_symlink(), dangling)
                            if not dangling:
                                self.assertEqual(profile.read_bytes(), b"existing profile")
                            self.assertFalse(report.exists())
                        finally:
                            profile.unlink()

    def test_wrong_application_or_group_is_denied(self):
        for key, value in (
            (APP_ENTITLEMENT, f"{self.team}.*"),
            (APP_ENTITLEMENT, f"{self.team}.{APP_ID}.acceptance"),
            (TEAM_ENTITLEMENT, "OTHERTEAM1"),
            (GROUP_ENTITLEMENT, ["OTHERTEAM1.*"]),
            (GROUP_ENTITLEMENT, ["*"]),
            (GROUP_ENTITLEMENT, [{"malformed": "group"}]),
            ("com.apple.security.get-task-allow", True),
        ):
            with self.subTest(key=key, value=value):
                profile = copy.deepcopy(self.profile)
                profile["Entitlements"][key] = value
                with self.assertRaises(ValueError):
                    claimed_vault_entitlements(profile, self.team, self.certificate, self.now)


if __name__ == "__main__":
    unittest.main()
