"""Exercise the normal DSH staging wrapper on an owned fake build directory."""
import json
import os
from pathlib import Path
import shutil
import signal
import subprocess
import sys
import tempfile
import time

REPO = Path(__file__).resolve().parents[1]


def verify(root):
    scripts = root / "scripts"
    scripts.mkdir()
    for name in ("stage-macos-dsh-assets.sh", "macos-dsh-asset-manifest.c"):
        shutil.copyfile(REPO / "scripts" / name, scripts / name)
    core, product = root / "build/core", root / "product"
    resources = product / "Fixture.app/Contents/Resources"
    core.mkdir(parents=True)
    resources.mkdir(parents=True)
    expected = (core / "extension-assets", resources / "ExtensionAssets")

    shim = root / "shim"
    shim.mkdir()
    python = shim / "python3"
    python.write_text('#!/bin/sh\nexec "$FIXTURE_PYTHON" "$FIXTURE_PRODUCER" "$@"\n')
    python.chmod(0o700)
    producer = root / "producer.py"
    producer.write_text(
        "import os, subprocess, sys, time\n"
        "from pathlib import Path\n"
        "assert sys.argv[1:3] == ['-B', 'scripts/prepare-dsh-assets.py']\n"
        "target, native = Path(sys.argv[3]), sys.argv[5]\n"
        "assert not target.exists()\n"
        "target.mkdir()\n"
        "(target/'fixture.js').write_text(os.environ['FIXTURE_VALUE'])\n"
        "mode = os.environ.get('FIXTURE_MODE')\n"
        "if mode == 'fail': raise SystemExit(42)\n"
        "if mode == 'hold':\n"
        "    Path(os.environ['FIXTURE_READY']).touch()\n"
        "    while True: time.sleep(.1)\n"
        "subprocess.run([native, str(target), str(target/'assets.json'), 'fixture', 'fixture', 'fixture'], check=True)\n"
    )
    ready = root / "ready"
    env = dict(os.environ, PATH=f'{shim}:{os.environ["PATH"]}', FIXTURE_PYTHON=sys.executable,
               FIXTURE_PRODUCER=str(producer), FIXTURE_READY=str(ready))
    command = ["sh", str(scripts / "stage-macos-dsh-assets.sh"), str(core), str(product), str(resources)]

    def run(value, status=0, **options):
        result = subprocess.run(command, env=dict(env, FIXTURE_VALUE=value, **options),
                                capture_output=True, text=True, timeout=20)
        assert result.returncode == status, result

    def inspect(value):
        for tree in expected:
            assert (tree / "fixture.js").read_text() == value
            assert sorted(path.name for path in tree.iterdir()) == ["assets.json", "fixture.js"]
            entries = json.loads((tree / "assets.json").read_text())["files"]
            assert [item["path"] for item in entries] == ["fixture.js"]
        assert (expected[0] / "assets.json").read_bytes() == (expected[1] / "assets.json").read_bytes()

    run("initial")
    inspect("initial")
    for tree in expected:
        (tree / "retired.js").touch()
    (resources / "ExtensionAssets.next").mkdir()
    run("replacement")
    inspect("replacement")
    assert not (resources / "ExtensionAssets.next").exists()
    print("PASS fresh publish and atomic replacement excluded existing stale files")

    run("partial", status=42, FIXTURE_MODE="fail")
    inspect("replacement")
    assert not list(product.glob(".dunlin-extension-assets.*"))
    assert not list(core.glob(".dunlin-extension-assets.*"))
    print("PASS producer failure preserved both published trees and cleaned candidate stages")

    interrupted = subprocess.Popen(command, env=dict(env, FIXTURE_VALUE="interrupted", FIXTURE_MODE="hold"),
                                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, start_new_session=True)
    try:
        deadline = time.monotonic() + 20
        while not ready.exists() and interrupted.poll() is None and time.monotonic() < deadline:
            time.sleep(.03)
        assert ready.exists() and interrupted.poll() is None
    finally:
        if interrupted.poll() is None:
            os.killpg(interrupted.pid, signal.SIGKILL)
        interrupted.wait(timeout=5)
    assert interrupted.returncode == -signal.SIGKILL
    inspect("replacement")
    assert list(core.glob(".dunlin-extension-assets.*"))
    run("recovered")
    inspect("recovered")
    print("PASS SIGKILL during assembly preserved published trees; rerun ignored abandoned stages")

    target = expected[1]
    held = resources / "held"
    target.rename(held)
    target.symlink_to(held, target_is_directory=True)
    run("refused", status=1)
    assert target.is_symlink() and (held / "fixture.js").read_text() == "recovered"
    print("PASS native publisher refused a destination symlink and preserved its original directory")


def verify_notices(root):
    helper = root / "notices-tool"
    subprocess.run(["xcrun", "clang", "-std=c11", "-D_DARWIN_C_SOURCE", "-Wall", "-Wextra", "-Werror",
                    "-framework", "CoreFoundation", str(REPO / "scripts/macos-dsh-asset-manifest.c"),
                    "-lsqlite3", "-o", str(helper)], check=True)
    package = root / "node_modules/@owned/browser"
    package.mkdir(parents=True)
    metadata = package / "package.json"
    metadata.write_text('{"version":"1.2.3"}')
    notice = package / "LICENSE"
    notice.write_text("Owned browser license ©\n")
    lock = root / "package-lock.json"
    lock.write_text(json.dumps({"packages": {
        "": {}, "node_modules/@owned/browser": {"version": "1.2.3", "license": "MIT"},
        "node_modules/optional-absent": {"version": "1.0.0", "optional": True},
    }}))

    def generate(name, status):
        output = root / name
        output.mkdir()
        result = subprocess.run([helper, "notices", root, lock, output], capture_output=True, timeout=10)
        assert result.returncode == status, result
        return output

    output = generate("healthy", 0)
    expected = [{"package": "node_modules/@owned/browser", "version": "1.2.3",
                 "license": "MIT", "files": ["@owned__browser__LICENSE"]}]
    assert (output / "index.json").read_text() == json.dumps(expected, indent=2) + "\n"
    assert (output / expected[0]["files"][0]).read_bytes() == notice.read_bytes()
    metadata.write_text('{"version":"0.0.0"}')
    generate("wrong-version", 1)
    metadata.write_text('{"version":"1.2.3"}')
    notice.rename(package / "original")
    notice.symlink_to(package / "original")
    generate("symlink-notice", 1)
    package.rename(root / "removed")
    generate("missing-required", 1)
    print("PASS generated notice bytes and index; optional absence accepted, wrong version, links and missing required rejected")


if __name__ == "__main__":
    assert sys.platform == "darwin"
    with tempfile.TemporaryDirectory(prefix="dunlin-dsh-publication-") as work:
        root = Path(work).resolve()
        verify(root)
        verify_notices(root)
