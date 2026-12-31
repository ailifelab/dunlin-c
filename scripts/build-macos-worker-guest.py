#!/usr/bin/env python3
"""Build the locked Linux ARM64 Worker image without repository access."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

REPO = Path(__file__).resolve().parent.parent
DETAILS = Path("scripts/worker-guest")
BUILDER = "sha256:4f2e90e4942579dac349e98d3c7ab6fed49d94320d49a7ead0671e33dbde58fb"
SOURCES = (
    "include/dunlin/desktop.h",
    "include/dunlin/plugin_port.h",
    "include/dunlin/hooks.h",
    "include/dunlin/worker_resources.h",
    "include/dunlin/deepseek_account.h",
    "include/dunlin/plan_account.h",
    "include/dunlin/agent_presentation.h",
    "include/dunlin/model_credentials.h",

    "dunlin-compact/platform/macos/worker_guest_python_bootstrap.c",
    "dunlin-compact/platform/macos/worker_guest_transport.h",
    "dunlin-compact/platform/macos/worker_guest_init.sh",
    "dunlin-compact/platform/script_seccomp.h",
    "hosts/python/worker.py",
    "hosts/python/sandbox_linux.py",
    "hosts/node-dsh/workflow-worker.mjs",
    "hosts/node-dsh/workflow-runtime.mjs",
    "hosts/node-dsh/ptc-worker.mjs",
    "hosts/node-dsh/native_bridge.mjs",
    "compat/dsh/vendor/workflow/guest.mjs",
)


def digest(path):
    value = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            value.update(block)
    return value.hexdigest()


def build(downloads, output):
    if output.exists() or output.is_symlink():
        raise ValueError("output must be a new directory")
    lock = REPO / DETAILS / "arm64.sha256"
    images = {}
    with tempfile.TemporaryDirectory(prefix=".worker-guest-", dir=output.parent) as temp:
        stage = Path(temp)
        verified = stage / "inputs"
        verified.mkdir()
        for line in lock.read_text().splitlines():
            match = re.fullmatch(r"([0-9a-f]{64})  ([a-zA-Z0-9_.+-]+)", line)
            if not match:
                raise ValueError("invalid guest input lock")
            sha, name = match.groups()
            if name in images or name in {".", ".."}:
                raise ValueError("invalid guest input name")
            snapshot = verified / name
            shutil.copyfile(downloads / name, snapshot)
            if digest(snapshot) != sha:
                raise ValueError("guest input hash mismatch: " + name)
            images[name] = sha

        src = stage / "src"
        result = stage / "result"
        result.mkdir()
        paths = list(SOURCES) + [str(DETAILS / name) for name in ("assemble.sh", "initramfs.py")]
        source_hashes = {}
        for name in paths:
            destination = src / name
            destination.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(REPO / name, destination)
            source_hashes[name] = digest(destination)

        subprocess.run([
            "docker", "run", "--rm", "--pull=never", "--platform=linux/arm64",
            "--network=none", "--env", "LC_ALL=C", "--env", "TZ=UTC",
            "--mount", f"type=bind,source={verified},target=/inputs,readonly",
            "--mount", f"type=bind,source={src},target=/src,readonly",
            "--mount", f"type=bind,source={result},target=/out",
            "--entrypoint", "/bin/sh", BUILDER, "/src/scripts/worker-guest/assemble.sh",
        ], check=True)
        manifest = {
            "architecture": "linux/arm64",
            "builder_image_id": BUILDER,
            "locked_inputs": images,
            "sources": source_hashes,
            "recipe": {
                str(lock.relative_to(REPO)): digest(lock),
                str(Path(__file__).resolve().relative_to(REPO)): digest(Path(__file__)),
            },
            "outputs": {name: digest(result / name) for name in ("kernel", "initramfs.gz")},
        }
        (result / "provenance.json").write_text(json.dumps(manifest, indent=2, sort_keys=True) + "\n")
        result.rename(output)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("downloads", type=Path, help="directory containing the locked upstream files")
    parser.add_argument("output", type=Path, help="new directory under an existing parent")
    args = parser.parse_args()
    try:
        build(args.downloads.absolute(), args.output.absolute())
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        parser.exit(1, f"Worker guest build failed: {error}\n")
