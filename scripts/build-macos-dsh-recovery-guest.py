#!/usr/bin/env python3
"""Extend an authenticated offline Worker boot image with locked DSH assets."""
import argparse
import gzip
import hashlib
import json
from pathlib import Path, PurePosixPath
import re
import shutil
import subprocess
import sys
import tempfile
import zlib

from macos_workspace_runner import WORKER, helper_file, verify_digest, verify_helper

sys.path.insert(0, str(Path(__file__).resolve().parent / "worker-guest"))
from initramfs import pack

ROOT = Path(__file__).resolve().parents[1]
BUILDER = "sha256:4f2e90e4942579dac349e98d3c7ab6fed49d94320d49a7ead0671e33dbde58fb"
GUEST_ASSETS = Path("opt/dunlin/recovery-assets")
ASSET_PREFIXES = ("hosts/node-dsh/", "compat/dsh/", "toolchain/")
BOOTSTRAP = Path("dunlin-compact/platform/macos/worker_guest_python_bootstrap.c")
INIT = Path("dunlin-compact/platform/macos/worker_guest_init.sh")
INSTALLER = Path("scripts/macos-workspace-helper-seal.sh")
BUILD_SOURCES = (
    BOOTSTRAP, INIT, BOOTSTRAP.with_name("worker_guest_transport.h"),
    Path("dunlin-compact/platform/script_seccomp.h"),
    Path("include/dunlin/hooks.h"),
    Path("include/dunlin/plugin_port.h"), Path("include/dunlin/desktop.h"),
    Path("include/dunlin/worker_resources.h"), Path("include/dunlin/deepseek_account.h"),
    Path("include/dunlin/plan_account.h"), Path("include/dunlin/agent_presentation.h"),
    Path("include/dunlin/model_credentials.h"), Path("include/dunlin/compact/http.h"),
)
MAX_IMAGE = 128 * 1024 * 1024
HEX_SHA256 = re.compile(r"[0-9a-f]{64}")


def digest(path):
    value = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            value.update(block)
    return value.hexdigest()


def expect_digest(path, expected):
    if not isinstance(expected, str) or not HEX_SHA256.fullmatch(expected) or digest(path) != expected:
        raise ValueError(f"SHA-256 mismatch for {path}")


def copy_verified(path, output, expected):
    if path.resolve(strict=True) != path or not path.is_file():
        raise ValueError(f"asset must be a direct regular file: {path}")
    output.parent.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(path, output)
    expect_digest(output, expected)
    output.chmod(0o644)


def extract_base(stage, index, checksum):
    index_copy = stage / "base-index.json"
    copy_verified(index, index_copy, checksum)
    identity = json.loads(index_copy.read_text())
    if identity.get("architecture") != "arm64":
        raise ValueError("base candidate is not macOS ARM64")
    archive = (ROOT / identity["signed_zip"]["path"]).resolve(strict=True)
    if archive.parent != index.parent or archive.suffix != ".zip":
        raise ValueError("base candidate archive must share the index directory")
    expect_digest(archive, identity["signed_zip"]["sha256"])
    extracted = stage / "base"
    subprocess.run(["ditto", "-x", "-k", str(archive), str(extracted)], check=True)
    app, = extracted.glob("*.app")
    if app.resolve(strict=True) != app:
        raise ValueError("base application must be a direct bundle")
    subprocess.run(["codesign", "--verify", "--deep", "--strict", str(app)], check=True)
    expect_digest(app / "Contents/MacOS/Dunlin Copilot",
                  identity["signed_images"]["MacOS/Dunlin Copilot"])
    executable = helper_file(app, WORKER)
    if executable is None:
        raise ValueError("base candidate lacks the signed Worker helper")
    verify_helper(executable, WORKER)
    verify_digest(app, executable, WORKER)
    return app / "Contents/Resources", identity


def check_arm64_elf(path):
    with path.open("rb") as stream:
        header = stream.read(20)
    if (len(header) != 20 or header[:6] != b"\x7fELF\x02\x01"
            or int.from_bytes(header[18:20], "little") != 183):
        raise ValueError(f"expected Linux ARM64 ELF: {path}")


def snapshot_assets(input_root, guest_root, checksum):
    manifest_path = guest_root / "assets.json"
    copy_verified(input_root / "assets.json", manifest_path, checksum)
    manifest = json.loads(manifest_path.read_text())
    pin = json.loads((ROOT / "compat/dsh/pin.json").read_text())
    if (manifest.get("protocol") != "dunlin.dsh.assets" or
            manifest.get("commit") != pin["commit"] or manifest.get("node") != "26.13.0" or
            manifest.get("dsh", pin["dsh"]) != pin["dsh"]):
        raise ValueError("recovery assets do not match the current pinned DSH runtime")
    members = {}
    for entry in manifest["files"]:
        name = entry["path"]
        path = PurePosixPath(name)
        if (path.is_absolute() or str(path) != name or ".." in path.parts or not path.parts
                or "\0" in name or "\\" in name):
            raise ValueError(f"invalid DSH asset path: {name!r}")
        if not name.startswith(ASSET_PREFIXES):
            continue
        if name in members:
            raise ValueError(f"duplicate DSH asset: {name}")
        members[name] = entry["sha256"]
        copy_verified(input_root / name, guest_root / name, entry["sha256"])
    required = {
        "hosts/node-dsh/worker.mjs": ROOT / "hosts/node-dsh/worker.mjs",
        "compat/dsh/pin.json": ROOT / "compat/dsh/pin.json",
        "toolchain/package-lock.json": ROOT / "hosts/node-dsh/toolchain-lock.json",
    }
    for name, expected in required.items():
        if members.get(name) != digest(expected):
            raise ValueError(f"recovery asset does not match its lock or source: {name}")
    for source in (ROOT / "hosts/node-dsh").glob("*.mjs"):
        if members.get(f"hosts/node-dsh/{source.name}") != digest(source):
            raise ValueError(f"recovery host source mismatch: {source.name}")
    esbuild = guest_root / "toolchain/node_modules/@esbuild/linux-arm64/bin/esbuild"
    check_arm64_elf(esbuild)
    esbuild.chmod(0o755)
    for name in members:
        path = guest_root / name
        if path.name.endswith(".node") or re.search(r"\.so(?:\.|$)", path.name):
            check_arm64_elf(path)
    # The sub-tree uses the project's existing runtime manifest format. Public
    # web/notice paths remain in the desktop bundle and outside the VM.
    manifest["files"] = [{"path": name, "sha256": sha} for name, sha in sorted(members.items())]
    manifest_path.write_text(json.dumps(manifest, indent=2, sort_keys=True) + "\n")
    return manifest, len(members)


def build_bootstrap(stage, overlay):
    source = stage / "src"
    hashes = {}
    for relative in BUILD_SOURCES:
        src = ROOT / relative
        checksum = digest(src)
        copy_verified(src, source / relative, checksum)
        hashes[str(relative)] = checksum
    if b"/opt/dunlin/recovery-assets" not in (source / BOOTSTRAP).read_bytes():
        raise ValueError("the offline bootstrap does not contain the DSH recovery worker role")
    result = stage / "compiled"
    result.mkdir()
    subprocess.run([
        "docker", "run", "--rm", "--pull=never", "--platform=linux/arm64", "--network=none",
        "--env", "LC_ALL=C", "--env", "TZ=UTC",
        "--mount", f"type=bind,source={source},target=/src,readonly",
        "--mount", f"type=bind,source={result},target=/out",
        "--entrypoint", "/usr/bin/gcc", BUILDER, "-static", "-Wall", "-Wextra", "-Werror",
        "-I/src/include", "/src/" + str(BOOTSTRAP), "-o", "/out/worker-bootstrap",
    ], check=True)
    target = overlay / "opt/dunlin/worker-bootstrap"
    check_arm64_elf(result / "worker-bootstrap")
    shutil.copyfile(result / "worker-bootstrap", target)
    target.chmod(0o755)
    shutil.copyfile(source / INIT, overlay / "init")
    (overlay / "init").chmod(0o755)
    return hashes


def append_overlay(ramdisk, overlay, destination):
    # 输入可能是旧版签名资源。先复用封存器校正已知旧镜像，再紧接一个 gzip 成员。
    # 四字节对齐只用于成员内部的 cpio 记录，压缩流之间不能插入零字节。
    subprocess.run(["/bin/sh", ROOT / INSTALLER, "--install-ramdisk", ramdisk, destination],
                   check=True)
    with destination.open("ab") as stream:
        with gzip.GzipFile(filename="", mode="wb", fileobj=stream, mtime=0) as archive:
            pack(archive, overlay)
    if destination.stat().st_size > MAX_IMAGE:
        raise ValueError("recovery image exceeds the worker signing image limit")
    subprocess.run(["/usr/bin/gzip", "-t", destination], check=True)


def build(index, index_sha, assets, assets_sha, output):
    if output.exists() or output.is_symlink():
        raise ValueError("output must be a new directory")
    with tempfile.TemporaryDirectory(prefix=".recovery-guest-", dir=output.parent) as tmp:
        stage = Path(tmp).resolve()
        base, identity = extract_base(stage, index, index_sha)
        overlay = stage / "overlay"
        guest_assets = overlay / GUEST_ASSETS
        manifest, count = snapshot_assets(assets, guest_assets, assets_sha)
        source_hashes = build_bootstrap(stage, overlay)
        for directory in overlay.rglob("*"):
            if directory.is_dir():
                directory.chmod(0o755)
        result = stage / "result"
        result.mkdir()
        kernel = base / WORKER.image_names[0]
        ramdisk = base / WORKER.image_names[1]
        shutil.copyfile(kernel, result / "kernel")
        append_overlay(ramdisk, overlay, result / "initramfs.gz")
        receipt = {
            "architecture": "linux/arm64",
            "base_candidate_index_sha256": index_sha,
            "base_candidate_archive_sha256": identity["signed_zip"]["sha256"],
            "base_images": {path.name: digest(path) for path in (kernel, ramdisk)},
            "builder_image_id": BUILDER,
            "guest_assets_path": "/" + GUEST_ASSETS.as_posix(),
            "linux_input_manifest_sha256": assets_sha,
            "linux_runtime_manifest_sha256": digest(guest_assets / "assets.json"),
            "linux_runtime_members": count,
            "dsh_commit": manifest["commit"],
            "source_files": source_hashes,
            "recipe": {
                str(Path(__file__).resolve().relative_to(ROOT)): digest(Path(__file__)),
                "scripts/worker-guest/initramfs.py": digest(ROOT / "scripts/worker-guest/initramfs.py"),
                str(INSTALLER): digest(ROOT / INSTALLER),
                str(INSTALLER.with_suffix(".c")): digest(ROOT / INSTALLER.with_suffix(".c")),
                str(BOOTSTRAP.with_name("worker_guest_layout.h")):
                    digest(ROOT / BOOTSTRAP.with_name("worker_guest_layout.h")),
                "zlib": zlib.ZLIB_RUNTIME_VERSION,
            },
            "outputs": {name: digest(result / name) for name in ("kernel", "initramfs.gz")},
        }
        (result / "provenance.json").write_text(json.dumps(receipt, indent=2, sort_keys=True) + "\n")
        result.rename(output)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("base_index", type=Path)
    parser.add_argument("base_index_sha256")
    parser.add_argument("linux_assets", type=Path)
    parser.add_argument("linux_assets_sha256")
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    try:
        build(args.base_index.resolve(strict=True), args.base_index_sha256,
              args.linux_assets.resolve(strict=True), args.linux_assets_sha256,
              args.output.absolute())
    except (OSError, ValueError, KeyError, TypeError, subprocess.CalledProcessError) as error:
        parser.exit(1, f"DSH recovery Worker build failed: {error}\n")


if __name__ == "__main__":
    main()
