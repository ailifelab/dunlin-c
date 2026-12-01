"""Verify the staged Virtualization helper from a signed application fixture."""

import hashlib
import os
from pathlib import Path
import shutil
import subprocess
import sys


ENTRY = Path("Contents/MacOS/stage-from-self")
HELPER = Path("Contents/Helpers/dunlin-workspace-guest-job")
DIGEST = Path("Contents/Resources/dunlin-workspace-guest-job.sha256")
ENTITLEMENTS = Path(__file__).resolve().parents[1] / "dunlin-compact/platform/macos/workspace_guest_job.entitlements"


def stage(app, parent, expected):
    parent.mkdir(mode=0o700)
    proc = subprocess.run([app / ENTRY, parent, "--guest"], capture_output=True, text=True, timeout=10)
    path = parent / HELPER.name
    if expected:
        assert proc.returncode == 0 and proc.stdout.strip() == str(path), proc
        assert path.read_bytes() == (app / HELPER).read_bytes()
        assert path.stat().st_mode & 0o777 == 0o500
    else:
        assert proc.returncode == 1 and not proc.stdout and not path.exists(), proc
    return path


def main():
    source, packaged, root = map(Path, sys.argv[1:])
    stage(source, root / "verified-source", True)
    staged = stage(packaged, root / "verified-package", True)

    for name in ("helper-replaced", "digest-forged", "digest-hardlink", "helper-symlink",
                 "wrong-identifier", "wrong-entitlement"):
        app = root / f"{name}.app"
        shutil.copytree(packaged, app)
        runner = app / "Contents/Helpers/dunlin-workspace-runner"
        if name in ("helper-replaced", "digest-forged"):
            shutil.copyfile(runner, app / HELPER)
            if name == "digest-forged":
                (app / DIGEST).write_bytes(hashlib.sha256(runner.read_bytes()).digest())
        elif name == "digest-hardlink":
            target = root / "digest-copy"
            (app / DIGEST).rename(target)
            os.link(target, app / DIGEST)
        elif name == "helper-symlink":
            (app / HELPER).unlink()
            (app / HELPER).symlink_to(packaged / HELPER)
        else:
            identifier = "com.ailifelab.dunlin.workspace-guest-job"
            options = []
            if name == "wrong-identifier":
                identifier = "org.dunlin.test.untrusted"
                options = ["--entitlements", ENTITLEMENTS]
            subprocess.run(["codesign", "--force", "--sign", "-", "--options", "runtime", "--identifier",
                            identifier, *options, app / HELPER], check=True)
            (app / DIGEST).write_bytes(hashlib.sha256((app / HELPER).read_bytes()).digest())
            subprocess.run(["codesign", "--force", "--sign", "-", app], check=True)
            subprocess.run(["codesign", "--verify", "--deep", "--strict", app], check=True)
        stage(app, root / name, False)
        print(f"PASS: rejected {name}", flush=True)

    print(staged)


if __name__ == "__main__":
    main()
