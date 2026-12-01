#!/usr/bin/python3 -I
"""Human-initiated Ubuntu package verifier and administrator installer."""
import argparse
import fcntl
import hashlib
import json
import os
from pathlib import Path
import re
import stat
import subprocess
import sys
import tempfile


PACKAGE = "dunlin-copilot"
RECEIPTS = Path("/var/lib/dunlin-admin-install")
SYSTEM_ENV = {"PATH": "/usr/sbin:/usr/bin:/sbin:/bin", "LC_ALL": "C"}
MAX_BYTES = 256 * 1024 * 1024


class Refusal(Exception):
    pass


def system(command, **options):
    return subprocess.run(command, env=SYSTEM_ENV, **options)


def output(command):
    process = system(command, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, check=True)
    return process.stdout.decode("utf-8").strip()


def stage(path, target, approved):
    checksum = hashlib.sha256()
    descriptor = os.open(path, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK | os.O_CLOEXEC)
    with os.fdopen(descriptor, "rb") as source, target.open("xb") as destination:
        status = os.fstat(source.fileno())
        if not stat.S_ISREG(status.st_mode) or not 0 < status.st_size <= MAX_BYTES:
            raise Refusal("expected a bounded regular package")
        total = 0
        for chunk in iter(lambda: source.read(1024 * 1024), b""):
            total += len(chunk)
            if total > MAX_BYTES:
                raise Refusal("package exceeds size limit")
            checksum.update(chunk)
            destination.write(chunk)
    if checksum.hexdigest() != approved:
        raise Refusal("package bytes do not match the independently approved SHA-256")


def inspect(package, approved, series):
    release = dict(line.rstrip().split("=", 1) for line in Path("/etc/os-release").read_text().splitlines()
                   if "=" in line)
    ubuntu = release.get("VERSION_ID", "").strip('"')
    if release.get("ID", "").strip('"') != "ubuntu" or ubuntu not in ("18.04", "24.04"):
        raise Refusal("only Ubuntu 18.04 and 24.04 are supported")
    if ubuntu != series:
        raise Refusal("host release differs from the independently approved Ubuntu target")
    fields = output(["/usr/bin/dpkg-deb", "--field", str(package), "Package", "Version", "Architecture",
                     "X-Dunlin-Ubuntu-Series"])
    info = dict(line.split(": ", 1) for line in fields.splitlines() if ": " in line)
    architecture = output(["/usr/bin/dpkg", "--print-architecture"])
    version = info.get("Version", "")
    if info.get("Package") != PACKAGE or architecture not in ("amd64", "arm64") or info.get("Architecture") != architecture:
        raise Refusal("package or architecture is outside this installer scope")
    if info.get("X-Dunlin-Ubuntu-Series", ubuntu) != ubuntu:
        raise Refusal("package metadata declares a different Ubuntu target")
    if not re.fullmatch(r"[0-9][0-9A-Za-z.+~:-]{0,79}", version):
        raise Refusal("invalid package version")
    return {"package": PACKAGE, "ubuntu": ubuntu, "architecture": architecture, "version": version,
            "sha256": approved}


def installed_version():
    result = system(["/usr/bin/dpkg-query", "-W", "-f=${Status}\t${Version}", PACKAGE],
                    stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
    if result.returncode == 1 and not result.stdout:
        return None
    if result.returncode:
        raise Refusal("cannot determine installed version")
    state, separator, version = result.stdout.decode("utf-8").partition("\t")
    if state.endswith(" not-installed") or state.endswith(" config-files"):
        return None
    if not separator or state != "install ok installed" or not version:
        raise Refusal("existing dpkg state requires administrator review")
    return version


def write_receipt(path, record):
    with path.open("x") as stream:
        json.dump(record, stream, sort_keys=True)
        stream.write("\n")
        stream.flush()
        os.fsync(stream.fileno())


def apply(package, info, receipts):
    if os.geteuid() != 0:
        raise Refusal("administrator must invoke this action directly; no elevation is performed")
    receipts.mkdir(mode=0o700, exist_ok=True)
    status = receipts.lstat()
    if not stat.S_ISDIR(status.st_mode) or status.st_uid != 0 or stat.S_IMODE(status.st_mode) != 0o700:
        raise Refusal("unsafe receipt directory")
    directory = os.open(receipts, os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW | os.O_CLOEXEC)
    final = receipts / (info["sha256"] + ".json")
    lock = None
    try:
        lock = os.open(".lock", os.O_RDWR | os.O_CREAT | os.O_NOFOLLOW | os.O_CLOEXEC, 0o600, dir_fd=directory)
        try:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError:
            raise Refusal("another administrator install is active") from None
        for receipt in receipts.glob("*.json"):
            try:
                record = json.loads(receipt.read_text())
                if record.get("status") != "installed":
                    raise Refusal("an administrator install is pending or unknown; inspect it before proceeding")
            except (ValueError, AttributeError):
                raise Refusal("unreadable administrator receipt; inspect it before proceeding") from None
        before = installed_version()
        if before and system(["/usr/bin/dpkg", "--compare-versions", info["version"], "lt", before]).returncode != 1:
            raise Refusal("downgrade or invalid comparison requires a separate administrator workflow")
        try:
            write_receipt(final, dict(info, previous_version=before, status="pending"))
        except FileExistsError:
            raise Refusal("receipt exists; inspect the previous result instead of replaying") from None
        os.fsync(directory)
        process = system(["/usr/bin/dpkg", "--refuse-downgrade", "--install", str(package)],
                         stdout=sys.stderr, stderr=sys.stderr)
        confirmed = process.returncode == 0 and installed_version() == info["version"]
        completed = dict(info, previous_version=before, status="installed" if confirmed else "unknown",
                         installer_exit=process.returncode)
        next_receipt = receipts / (info["sha256"] + ".next")
        write_receipt(next_receipt, completed)
        os.replace(next_receipt, final)
        os.fsync(directory)
        return completed
    finally:
        if lock is not None:
            os.close(lock)
        os.close(directory)


def main():
    arguments = argparse.ArgumentParser(description=__doc__)
    arguments.add_argument("package", type=Path)
    arguments.add_argument("--approve-sha256", required=True)
    arguments.add_argument("--ubuntu", required=True, choices=("18.04", "24.04"))
    arguments.add_argument("--apply", action="store_true")
    args = arguments.parse_args()
    if not re.fullmatch(r"[0-9a-f]{64}", args.approve_sha256):
        arguments.error("approval SHA-256 must be 64 lowercase hexadecimal digits")
    if args.apply and os.geteuid() != 0:
        arguments.error("--apply requires an administrator invoking the host adapter directly")
    os.umask(0o077)
    try:
        with tempfile.TemporaryDirectory(prefix="dunlin-admin-", dir="/var/tmp") as directory:
            package = Path(directory) / "approved.deb"
            stage(args.package, package, args.approve_sha256)
            metadata = inspect(package, args.approve_sha256, args.ubuntu)
            result = apply(package, metadata, RECEIPTS) if args.apply else dict(metadata, status="verified-only")
    except (OSError, subprocess.CalledProcessError, Refusal) as error:
        print("Installer stopped: {}".format(error), file=sys.stderr)
        return 1
    print(json.dumps(result, sort_keys=True))
    return int(result["status"] == "unknown")


if __name__ == "__main__":
    sys.exit(main())
