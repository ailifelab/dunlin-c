"""Signing policies and signed resource digests for nested macOS workspace helpers."""
import hashlib
import plistlib
import re
import stat
import subprocess
import sys
import tempfile
from pathlib import Path
from typing import NamedTuple

PLATFORM = Path(__file__).resolve().parents[1] / "dunlin-compact/platform/macos"


class Helper(NamedTuple):
    name: str
    identifier: str
    entitlements: Path
    image_names: tuple = ()
    manifest: str = ""


WORKER = Helper("dunlin-worker-guest-helper", "com.ailifelab.dunlin.worker-guest-helper",
                PLATFORM / "workspace_guest_job.entitlements",
                ("worker-guest-kernel", "worker-guest-base.gz"), "worker-guest.sha256")

WORKSPACE_HELPERS = (
    Helper("dunlin-workspace-runner", "com.ailifelab.dunlin.workspace-runner",
           PLATFORM / "workspace_runner.entitlements"),
    Helper("dunlin-workspace-guest-job", "com.ailifelab.dunlin.workspace-guest-job",
           PLATFORM / "workspace_guest_job.entitlements"),
)
HELPERS = (*WORKSPACE_HELPERS, WORKER)


def digest_file(app, helper):
    return app / "Contents/Resources" / (helper.manifest or helper.name + ".sha256")


def helper_file(app, helper):
    path = app / "Contents/Helpers" / helper.name
    if not path.exists() and not path.is_symlink():
        resources = app / "Contents/Resources"
        related = [digest_file(app, helper), *(resources / name for name in helper.image_names)]
        if any(item.exists() or item.is_symlink() for item in related):
            raise ValueError("nested helper missing for sealed digest: " + helper.name)
        return None
    info = path.lstat()
    if not stat.S_ISREG(info.st_mode) or info.st_nlink != 1 or path.resolve() != path:
        raise ValueError("invalid nested workspace helper path: " + helper.name)
    return path


def verify_helper(path, helper):
    subprocess.run(["codesign", "--verify", "--strict", f'-R=identifier "{helper.identifier}"', str(path)],
                   stdout=subprocess.PIPE, stderr=subprocess.STDOUT, check=True)
    signature = subprocess.run(["codesign", "-d", "--xml", "--entitlements", "-", "--verbose=2", str(path)],
                               stdout=subprocess.PIPE, stderr=subprocess.PIPE, check=True)
    flags = re.search(rb" flags=0x[0-9a-f]+\(([^)]*)\)", signature.stderr)
    expected = plistlib.loads(helper.entitlements.read_bytes())
    if (not flags or b"runtime" not in flags[1].split(b",") or not signature.stdout
            or plistlib.loads(signature.stdout) != expected):
        raise ValueError("wrong hardened runtime entitlements: " + helper.name)


def sealed_bytes(app, path, helper):
    digest = hashlib.sha256(path.read_bytes()).digest()
    for name in helper.image_names:
        image = app / "Contents/Resources" / name
        info = image.lstat()
        if (not stat.S_ISREG(info.st_mode) or info.st_nlink != 1 or image.resolve() != image
                or not 0 < info.st_size <= 128 * 1024 * 1024):
            raise ValueError("invalid worker guest image: " + name)
        digest += hashlib.sha256(image.read_bytes()).digest()
    return digest


def verify_digest(app, path, helper):
    resource = digest_file(app, helper)
    info = resource.lstat()
    expected = sealed_bytes(app, path, helper)
    if (not stat.S_ISREG(info.st_mode) or info.st_nlink != 1 or resource.resolve() != resource
            or info.st_size != len(expected) or resource.read_bytes() != expected):
        raise ValueError("invalid sealed digest: " + helper.name)


def seal_helper(app, helper):
    """Write the digest after signing the helper and before signing the app."""
    path = helper_file(app, helper)
    if path is None:
        raise ValueError("nested workspace helper is missing: " + helper.name)
    verify_helper(path, helper)
    resource = digest_file(app, helper)
    if (resource.parent.resolve() != resource.parent or resource.is_symlink()
            or (resource.exists() and (not resource.is_file() or resource.stat().st_nlink != 1))):
        raise ValueError("workspace helper digest path is aliased: " + helper.name)
    resource.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.NamedTemporaryFile(dir=resource.parent, delete=False) as output:
        temporary = Path(output.name)
    try:
        temporary.write_bytes(sealed_bytes(app, path, helper))
        temporary.chmod(0o644)
        temporary.replace(resource)
    finally:
        temporary.unlink(missing_ok=True)


if __name__ == "__main__":
    app = Path(sys.argv[1]).resolve(strict=True)
    for helper in WORKSPACE_HELPERS:
        seal_helper(app, helper)
