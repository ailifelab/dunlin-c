"""Verify the normal macOS base cache wrapper using an owned copy of the pinned cache."""
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

REPO = Path(__file__).resolve().parents[1]
INPUTS = [
    "scripts/build-macos-native-deps.sh", "scripts/build-macos-deps.py", "scripts/patch-json-c.py",
    "scripts/macos-build-files.h", "scripts/macos-native-cache.c", "vendor/native-macos/pins.json",
    "vendor/native-macos/json-c-release-free.json",
]


def verify(root, source):
    for name in INPUTS:
        target = root / name
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(REPO / name, target)
    prefix = root / "build/native-deps/macos26"
    shutil.copytree(source, prefix)
    manifest = prefix / "manifest.json"
    original = manifest.read_bytes()
    archive = prefix / "lib/libjson-c.a"
    original_archive = archive.read_bytes()

    home, scratch, shim = (root / name for name in ("home", "tmp", "shim"))
    for directory in (home, scratch, shim):
        directory.mkdir()
    env = dict(os.environ, HOME=str(home), TMPDIR=str(scratch))
    spy, python = root / "producer.called", shim / "python3"
    python.write_text('#!/bin/sh\nprintf "%s\\n" "$@" >> "$BASE_CACHE_PRODUCER"\nexit 43\n')
    python.chmod(0o700)
    watched = dict(env, PATH=f'{shim}:{env["PATH"]}', BASE_CACHE_PRODUCER=str(spy))
    cold = [sys.executable, "-B", "scripts/build-macos-deps.py"]
    hot = ["sh", "scripts/build-macos-native-deps.sh"]

    def run(command, code=0, selected=None, environment=watched):
        process = subprocess.run(command, cwd=root, env=environment, capture_output=True, text=True, timeout=30)
        expected = "" if selected is None else str(selected) + "\n"
        assert (process.returncode, process.stdout) == (code, expected), process
        return process

    run(cold, selected=prefix, environment=env)
    run(hot, selected=prefix)
    artifacts = json.loads(original)["artifacts"]
    for item in artifacts:
        assert hashlib.sha256((prefix / item["path"]).read_bytes()).hexdigest() == item["sha256"]
    print(f"PASS old and C hot paths selected the same prefix and {len(artifacts)} pinned artifact hashes")

    def reject(description, raw, diagnostic=None):
        manifest.write_bytes(raw)
        error = run(hot, code=2).stderr
        assert "invalid" in error
        if diagnostic:
            assert diagnostic in error, error
            assert diagnostic in run(hot + ["--cache-only"], code=2).stderr
        assert not spy.exists() and manifest.read_bytes() == raw
        manifest.write_bytes(original)
        print(f"PASS {description} was rejected without a cold fallback")

    for omitted in ("lib/libssl.a", "include/openssl/x509.h"):
        document = json.loads(original)
        document["artifacts"] = [item for item in artifacts if item["path"] != omitted]
        altered = json.dumps(document).encode()
        manifest.write_bytes(altered)
        run(cold, selected=prefix, environment=env)
        reject(f"record omitted for {omitted}", altered)

    document = json.loads(original)
    document["key"]["compiler"] = "foreign clang"
    reject("foreign toolchain", json.dumps(document).encode(), "compiler mismatch")
    document = json.loads(original)
    document["key"]["sdk"] = "older SDK"
    reject("SDK upgrade", json.dumps(document).encode(), "sdk mismatch")
    document = json.loads(original)
    document["artifacts"].append(artifacts[0])
    reject("duplicate artifact", json.dumps(document).encode())
    reject("invalid JSON", b"{\"key\":")
    reject("JSON5 comments", b"{/* not strict JSON */" + original[1:])
    reject("invalid UTF-8", original.replace(b'"limits": "', b'"limits": "\xff', 1))
    reject("decoded NUL", original.replace(b'"limits": "', b'"limits": "\\u0000', 1))
    manifest.write_bytes(original.replace(b'"limits": "', b'"limits": "\\\\u0000', 1))
    run(hot, selected=prefix)
    manifest.write_bytes(original)

    archive.write_bytes(original_archive[:-1])
    run(hot, code=2)
    archive.write_bytes(original_archive)
    extra = prefix / "include/unlisted.h"
    extra.touch()
    run(hot, code=2)
    extra.unlink()
    link = prefix / "lib/libssl.a"
    held = root / "libssl.original"
    link.rename(held)
    link.symlink_to(held)
    run(hot, code=2)
    link.unlink()
    held.rename(link)
    assert not spy.exists()
    print("PASS changed bootstrap library, extra file, and matching symlink fail closed")

    manifest.unlink()
    run(hot + ["--cache-only"], code=3)
    assert not spy.exists()
    run(hot, code=43)
    assert spy.read_text().splitlines() == ["-B", "scripts/build-macos-deps.py"]
    manifest.write_bytes(original)
    run(hot, selected=prefix)
    assert not list(scratch.iterdir())
    print("PASS only the missing cache calls the prior producer and scratch outputs are removed")


if __name__ == "__main__":
    assert sys.platform == "darwin"
    with tempfile.TemporaryDirectory(prefix="dunlin-native-cache-") as temporary:
        verify(Path(temporary).resolve(), Path(sys.argv[1]).resolve(strict=True))
