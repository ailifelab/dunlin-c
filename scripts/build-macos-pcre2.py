#!/usr/bin/env python3
"""Build the pinned local macOS static 8-bit PCRE2. Stdout is only its prefix."""
import errno
import hashlib
import json
from pathlib import Path, PurePosixPath
import platform
import shutil
import subprocess
import sys
import tarfile
import tempfile
import urllib.request


ROOT = Path(__file__).resolve().parents[1]
PIN_PATH = ROOT / "vendor/native-macos/pcre2.json"
ARTIFACTS = ("LICENSE", "include/pcre2.h", "lib/libpcre2-8.a")


def sha256(path):
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(block)
    return digest.hexdigest()


def output(*args):
    return subprocess.check_output(args, cwd=ROOT, text=True).strip()


def verify(prefix, key):
    if prefix.is_symlink() or not prefix.is_dir():
        raise RuntimeError(f"Invalid PCRE2 prefix: {prefix}")
    manifest = prefix / "manifest.json"
    if not manifest.is_file() or manifest.is_symlink():
        raise RuntimeError(f"Missing PCRE2 prefix manifest: {prefix}")
    saved = json.loads(manifest.read_text())
    expected_paths = {*ARTIFACTS, "manifest.json"}
    files = {path.relative_to(prefix).as_posix() for path in prefix.rglob("*") if not path.is_dir()}
    if files != expected_paths or saved["key"] != key:
        raise RuntimeError(f"PCRE2 prefix identity mismatch: {prefix}")
    if tuple(item["path"] for item in saved["artifacts"]) != ARTIFACTS:
        raise RuntimeError(f"PCRE2 prefix artifact list mismatch: {prefix}")
    if (prefix / "include").is_symlink() or (prefix / "lib").is_symlink():
        raise RuntimeError(f"PCRE2 prefix contains linked artifact directories: {prefix}")
    for item in saved["artifacts"]:
        path = prefix / item["path"]
        if path.is_symlink() or not path.is_file() or sha256(path) != item["sha256"]:
            raise RuntimeError(f"PCRE2 artifact hash mismatch: {path}")


def fetch(pin, archive):
    cached = ROOT / "build/native-deps/downloads" / Path(pin["url"]).name
    if cached.is_symlink() or (cached.exists() and not cached.is_file()):
        raise RuntimeError("Invalid PCRE2 source archive")
    if cached.exists():
        source = cached.open("rb")
    else:
        request = urllib.request.Request(pin["url"], headers={"User-Agent": "Dunlin-C-native-build"})
        source = urllib.request.urlopen(request, timeout=60)
    with source:
        if hasattr(source, "url") and not source.url.startswith("https://"):
            raise RuntimeError("Non-HTTPS PCRE2 source redirect")
        blob = source.read(8 * 1024 * 1024 + 1)
        if len(blob) > 8 * 1024 * 1024:
            raise RuntimeError("PCRE2 source download exceeds 8 MiB")
    with archive.open("xb") as stream:
        stream.write(blob)
    if sha256(archive) != pin["sha256"]:
        raise RuntimeError("PCRE2 source archive hash mismatch")


def unpack(archive, scratch, source_name):
    with tarfile.open(archive, "r:gz") as tar:
        entries = tar.getmembers()
        seen = set()
        for entry in entries:
            path = PurePosixPath(entry.name)
            if (not path.parts or path.parts[0] != source_name or ".." in path.parts
                    or path in seen or not (entry.isdir() or entry.isfile())):
                raise RuntimeError(f"Unsupported PCRE2 archive entry: {entry.name}")
            seen.add(path)
        for entry in entries:
            destination = scratch / entry.name
            if entry.isdir():
                destination.mkdir(parents=True, exist_ok=True)
            else:
                destination.parent.mkdir(parents=True, exist_ok=True)
                with tar.extractfile(entry) as source, destination.open("xb") as stream:
                    shutil.copyfileobj(source, stream)
                destination.chmod(entry.mode & 0o777)
    return scratch / source_name


def build(scratch, prefix, pin, key):
    archive = scratch / "source.tar.gz"
    fetch(pin, archive)
    source = unpack(archive, scratch, f"pcre2-{pin['version']}")
    objects = scratch / "objects"
    result = scratch / "prefix"
    (result / "include").mkdir(parents=True)
    (result / "lib").mkdir()
    options = {
        "CMAKE_BUILD_TYPE": "Release",
        "CMAKE_C_COMPILER": key["clang"],
        "CMAKE_C_FLAGS": "",
        "CMAKE_MACOSX_RPATH": "OFF",
        "CMAKE_OSX_ARCHITECTURES": key["arch"],
        "CMAKE_OSX_DEPLOYMENT_TARGET": pin["deployment"],
        "CMAKE_OSX_SYSROOT": key["sdk_path"],
        "CMAKE_ARCHIVE_OUTPUT_DIRECTORY": str(result / "lib"),
        "BUILD_STATIC_LIBS": "ON",
        "BUILD_SHARED_LIBS": "OFF",
        "PCRE2_BUILD_PCRE2_8": "ON",
        "PCRE2_BUILD_PCRE2_16": "OFF",
        "PCRE2_BUILD_PCRE2_32": "OFF",
        "PCRE2_BUILD_PCRE2GREP": "OFF",
        "PCRE2_BUILD_TESTS": "OFF",
        "PCRE2_SUPPORT_UNICODE": "ON",
        "PCRE2_SUPPORT_JIT": "OFF",
    }
    generator = "Unix Makefiles"
    subprocess.run(["cmake", "-G", generator, "-S", source, "-B", objects,
                    *[f"-D{name}={value}" for name, value in options.items()]],
                   cwd=scratch, check=True, stdout=sys.stderr, stderr=subprocess.STDOUT)
    subprocess.run(["cmake", "--build", objects, "--target", "pcre2-8-static", "--parallel", "4"],
                   cwd=scratch, check=True, stdout=sys.stderr, stderr=subprocess.STDOUT)
    shutil.copyfile(objects / "interface/pcre2.h", result / "include/pcre2.h")
    shutil.copyfile(source / "LICENCE.md", result / "LICENSE")
    manifest = dict(key=key, pin=pin, generator=generator, options=options,
                    artifacts=[dict(path=name, sha256=sha256(result / name)) for name in ARTIFACTS])
    (result / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
    verify(result, key)
    try:
        if not prefix.exists() and not prefix.is_symlink():
            result.rename(prefix)
    except OSError as error:
        if error.errno not in (errno.EEXIST, errno.ENOTEMPTY):
            raise
    verify(prefix, key)


def main():
    arch = platform.machine()
    if platform.system() != "Darwin" or arch not in ("arm64", "x86_64"):
        raise SystemExit("This PCRE2 builder requires macOS on arm64 or x86_64")
    pin = json.loads(PIN_PATH.read_text())
    sdk_path = Path(output("xcrun", "--show-sdk-path")).resolve(strict=True)
    key = dict(pin_sha256=sha256(PIN_PATH), builder_sha256=sha256(Path(__file__)),
               arch=arch, sdk=output("xcrun", "--show-sdk-version"),
               sdk_path=str(sdk_path), clang=output("xcrun", "--find", "clang"),
               compiler=output("xcrun", "clang", "--version").splitlines()[0],
               cmake=output("cmake", "--version").splitlines()[0])
    identity = hashlib.sha256(json.dumps(key, sort_keys=True).encode()).hexdigest()[:16]
    base = ROOT / "build/native-deps"
    base.mkdir(parents=True, exist_ok=True)
    prefix = base / f"pcre2-{pin['version']}-macos{pin['deployment']}-{arch}-{identity}"
    if prefix.exists() or prefix.is_symlink():
        verify(prefix, key)
    else:
        with tempfile.TemporaryDirectory(prefix=".pcre2-build-", dir=base) as directory:
            build(Path(directory), prefix, pin, key)
    print(prefix)


if __name__ == "__main__":
    main()
