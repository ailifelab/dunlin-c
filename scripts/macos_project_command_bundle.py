"""Signing policy for the Copilot project-command app and its private tools."""

from pathlib import Path
import plistlib
import subprocess


IDENTIFIER = "org.dunlin.desktop.project-command"
ENTITLEMENTS = (Path(__file__).resolve().parents[1] /
                "dunlin-copilot/macos/Configuration/ProjectCommandRunner.entitlements")
EXECUTABLES = ("dunlin-project-command", "dunlin-project-command-supervisor", "npm")


def project_command_bundle(app):
    bundle = app / "Contents/Helpers/Dunlin Project Command.app"
    if bundle.is_symlink():
        raise ValueError("project command bundle is aliased")
    if not bundle.exists():
        return None
    if not bundle.is_dir() or bundle.resolve(strict=True) != bundle:
        raise ValueError("invalid project command bundle path")
    for name in EXECUTABLES:
        member = bundle / "Contents/MacOS" / name
        if member.resolve(strict=True) != member or not member.is_file() or member.stat().st_nlink != 1:
            raise ValueError(f"invalid project command member {name}")
    return bundle


def signing_commands(bundle, identity, timestamp):
    base = ["codesign", "--force", "--options", "runtime", timestamp, "--sign", identity]
    macos = bundle / "Contents/MacOS"
    return [
        [*base, "--identifier", IDENTIFIER + ".npm", str(macos / "npm")],
        [*base, "--identifier", IDENTIFIER + "-supervisor", str(macos / "dunlin-project-command-supervisor")],
        [*base, "--entitlements", str(ENTITLEMENTS), str(bundle)],
    ]


def verify_project_command(bundle):
    macos = bundle / "Contents/MacOS"
    for path, identifier in ((bundle, IDENTIFIER), (macos / "npm", IDENTIFIER + ".npm"),
                             (macos / "dunlin-project-command-supervisor", IDENTIFIER + "-supervisor")):
        subprocess.run(["codesign", "--verify", "--strict", "--deep", f'-R=identifier "{identifier}"', path],
                       check=True, capture_output=True)
        claims = subprocess.check_output(["codesign", "--display", "--entitlements", "-", "--xml", path],
                                         stderr=subprocess.PIPE)
        expected = plistlib.loads(ENTITLEMENTS.read_bytes()) if path == bundle else {}
        actual = plistlib.loads(claims) if claims else {}
        if actual != expected:
            raise ValueError(f"project command entitlements differ from the signing policy for {path.name}")
