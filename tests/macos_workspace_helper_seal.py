"""Compare the normal Xcode seal driver against the packaging Python oracle."""
import hashlib
import os
from pathlib import Path
import plistlib
import shutil
import stat
import subprocess
import sys
import tempfile

from macos_helper_runtime import WORKSPACE_HELPERS, digest_file, sign


SCRIPTS = Path(__file__).resolve().parents[1] / "scripts"
RUNNER, GUEST = WORKSPACE_HELPERS
COMMANDS = (
    [sys.executable, "-B", SCRIPTS / "macos_workspace_runner.py"],
    ["/bin/sh", SCRIPTS / "macos-workspace-helper-seal.sh"],
)
SIGNATURE_MARKER = b"Opaque workspace seal fixture"


def helper_file(app, policy):
    return app / "Contents/Helpers" / policy.name


def sha256(path):
    return hashlib.sha256(path.read_bytes()).digest()


def seal(command, app, ok=True):
    result = subprocess.run([*command, app], capture_output=True)
    assert result.returncode == (0 if ok else 1), (app, result)
    if not ok:
        assert result.stderr, result
        print(f"  {Path(command[-1]).name} exit {result.returncode}: "
              + result.stderr.decode(errors="replace").splitlines()[-1])


def positive(root, fixture):
    expected = [sha256(helper_file(fixture, policy)) for policy in WORKSPACE_HELPERS]
    for index, command in enumerate(COMMANDS):
        app = root / f"Positive {index}.app"
        shutil.copytree(fixture, app)
        alias = root / f"Build alias {index}.app"
        alias.symlink_to(app, target_is_directory=True)
        manifests = [digest_file(app, policy) for policy in WORKSPACE_HELPERS]
        for phase in ("fresh", "replace"):
            if phase == "replace":
                for manifest in manifests:
                    manifest.write_bytes(b"stale digest")
            seal(command, alias)
            assert [manifest.read_bytes() for manifest in manifests] == expected
            assert all(stat.S_IMODE(manifest.stat().st_mode) == 0o644 for manifest in manifests)
            assert not list(manifests[0].parent.glob(".helper-digest.*"))
    print("PASS fresh and replacement seals through app root alias, byte-identical SHA-256 and modes")
    for policy, digest in zip(WORKSPACE_HELPERS, expected):
        print(f"  {policy.name} {digest.hex()}")


def negative(root, fixture, altered, case, *, target=GUEST, prior=False):
    label = f"{case} with prior digest" if prior else case
    for index, command in enumerate(COMMANDS):
        app = root / f"{label} {index}.app"
        shutil.copytree(fixture, app)
        helper = helper_file(app, target)
        manifest = digest_file(app, target)
        sentinel = app / "external"
        sentinel.write_bytes(b"external bytes")
        if prior:
            manifest.parent.mkdir()
            manifest.write_bytes(b"previous digest")

        if case in altered:
            shutil.copy2(altered[case], helper)
        elif case == "missing helper":
            helper.unlink()
        elif case == "helper symlink" or case == "dangling helper symlink":
            original = app / "aliased helper"
            helper.rename(original)
            helper.symlink_to(original if case == "helper symlink" else app / "absent")
        elif case == "helper hard link":
            os.link(helper, app / "aliased helper")
        elif case == "aliased Helpers parent":
            original = app / "aliased Helpers"
            helper.parent.rename(original)
            helper.parent.symlink_to(original, target_is_directory=True)
        elif case == "Resources symlink" or case == "dangling Resources symlink":
            original = app / "aliased Resources"
            if case == "Resources symlink":
                original.mkdir()
            manifest.parent.symlink_to(original, target_is_directory=True)
        elif case == "digest symlink" or case == "digest hard link":
            manifest.parent.mkdir()
            if case == "digest symlink":
                manifest.symlink_to(sentinel)
            else:
                os.link(sentinel, manifest)
        else:
            raise AssertionError(case)

        print(f"  {case}", end=" ")
        seal(command, app, ok=False)
        assert sentinel.read_bytes() == b"external bytes"
        if prior:
            assert manifest.read_bytes() == b"previous digest"
        elif case.startswith("digest "):
            assert manifest.samefile(sentinel)
            assert manifest.is_symlink() == (case == "digest symlink")
        else:
            assert not manifest.exists() and not manifest.is_symlink()
        if case.endswith("Resources symlink"):
            assert manifest.parent.is_symlink()
            original = app / "aliased Resources"
            assert (list(original.iterdir()) == [] if original.exists()
                    else case == "dangling Resources symlink")
        if target == GUEST:
            runner = digest_file(app, RUNNER)
            assert runner.read_bytes() == sha256(helper_file(app, RUNNER))
        else:
            assert not digest_file(app, GUEST).exists()
        assert not list(manifest.parent.glob(".helper-digest.*"))
    print(f"PASS {label}")


def signed_variants(root, executable):
    expected = plistlib.loads(GUEST.entitlements.read_bytes())
    variants = (
        ("extra entitlement", {**expected, "com.apple.security.app-sandbox": True}, True, GUEST.identifier),
        ("missing entitlement", {}, True, GUEST.identifier),
        ("wrong entitlement value", dict.fromkeys(expected, False), True, GUEST.identifier),
        ("wrong identifier", expected, True, RUNNER.identifier),
        ("no hardened runtime", expected, False, GUEST.identifier),
        ("corrupted signature", expected, True, GUEST.identifier),
    )
    altered = {}
    for case, entitlements, runtime, identifier in variants:
        path = root / case
        plist = root / "variant.plist"
        plist.write_bytes(plistlib.dumps(entitlements))
        shutil.copy2(executable, path)
        sign(path, identifier, plist, runtime=runtime)
        if case == "corrupted signature":
            data = path.read_bytes()
            assert data.count(SIGNATURE_MARKER) == 1
            path.write_bytes(data.replace(SIGNATURE_MARKER, b"X" + SIGNATURE_MARKER[1:]))
        altered[case] = path

    unsigned = root / "unsigned helper"
    shutil.copy2(executable, unsigned)
    subprocess.run(["/usr/bin/codesign", "--remove-signature", unsigned], check=True)
    altered["unsigned helper"] = unsigned
    return altered


def main():
    with tempfile.TemporaryDirectory(prefix="macos-workspace-helper-seal-") as folder:
        root = Path(folder).resolve()
        source = root / "main.c"
        source.write_bytes(b'#include <stdio.h>\nint main(void) { return puts("'
                           + SIGNATURE_MARKER + b'") < 0; }\n')
        executable = root / "fixture"
        subprocess.run(["xcrun", "clang", "-std=c11", source, "-o", executable], check=True)
        fixture = root / "Fixture.app"
        for policy in WORKSPACE_HELPERS:
            helper = helper_file(fixture, policy)
            helper.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(executable, helper)
            # Sign with equivalent dictionary values in reverse key order and different formatting.
            entitlements = plistlib.loads(policy.entitlements.read_bytes())
            reordered = root / "reordered.plist"
            reordered.write_bytes(plistlib.dumps(dict(reversed(list(entitlements.items()))), sort_keys=False))
            assert reordered.read_bytes() != policy.entitlements.read_bytes()
            sign(helper, policy.identifier, reordered)

        positive(root, fixture)
        altered = signed_variants(root, executable)
        for case in (*altered, "missing helper", "helper symlink", "dangling helper symlink",
                     "helper hard link", "digest symlink", "digest hard link"):
            negative(root, fixture, altered, case)
        for case in ("aliased Helpers parent", "Resources symlink", "dangling Resources symlink"):
            negative(root, fixture, altered, case, target=RUNNER)
        for case in ("missing helper", "wrong entitlement value", "corrupted signature"):
            negative(root, fixture, altered, case, prior=True)


if __name__ == "__main__":
    main()
