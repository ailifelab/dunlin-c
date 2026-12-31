"""Compare normal Worker guest image staging against the retained Python entry."""
import argparse
import hashlib
import os
from pathlib import Path
import shutil
import stat
import subprocess
import sys
import tempfile

from macos_helper_runtime import FIXTURE, sign
from macos_workspace_runner import WORKER, helper_file

ROOT = Path(__file__).resolve().parents[1]
SCRIPTS = ROOT / "scripts"
COMMANDS = (
    [sys.executable, "-B", SCRIPTS / "seal-macos-worker-guest.py"],
    ["/bin/sh", SCRIPTS / "macos-workspace-helper-seal.sh", "--worker"],
)
NAMES = (*WORKER.image_names, WORKER.manifest)
KERNEL, BASE = b"k", b"synthetic base\x00\xff\n" * 4096
OLD = (b"old kernel", b"old ramdisk", b"prior manifest")


def digest(*contents):
    return b"".join(hashlib.sha256(data).digest() for data in contents)


def destinations(app):
    return tuple(app / "Contents/Resources" / name for name in NAMES)


def expect(app, contents):
    paths = destinations(app)
    for path, data in zip(paths, contents):
        if data is None:
            assert not path.exists() and not path.is_symlink(), path
        else:
            assert path.read_bytes() == data, path
    assert {path.name for path in paths[0].parent.iterdir()} == {
        name for name, data in zip(NAMES, contents) if data is not None
    }


def run(command, args, *, status=0, **kwargs):
    result = subprocess.run([*command, *args], capture_output=True, **kwargs)
    assert result.returncode == status, result
    return result


def compare(root, fixture, sources, bad, other_helpers):
    helper_bytes = helper_file(fixture, WORKER).read_bytes()
    expected = KERNEL, BASE, digest(helper_bytes, KERNEL, BASE)
    cases = (
        "fresh", "replace image aliases", "missing helper", "hard-linked helper", *other_helpers,
        "aliased Resources", "missing kernel", "empty kernel", "oversized kernel",
        "missing base", "nonregular base", "empty base", "oversized base",
        "directory at base destination", "aliased manifest",
    )
    for case in cases:
        for index, command in enumerate(COMMANDS):
            app = root / f"{case} {index}"
            shutil.copytree(fixture, app)
            kernel, base, manifest = destinations(app)
            helper = helper_file(app, WORKER)
            args = list(sources)
            after = expected
            prior = case != "fresh"
            if prior:
                kernel.parent.mkdir()
                for path, data in zip((kernel, base, manifest), OLD):
                    path.write_bytes(data)
                    path.chmod(0o600)

            if case == "replace image aliases":
                kernel.rename(app / "kernel peer")
                kernel.symlink_to(app / "kernel peer")
                os.link(base, app / "base peer")
            elif case == "missing helper":
                helper.unlink()
                after = OLD
            elif case == "hard-linked helper":
                os.link(helper, app / "helper peer")
                after = OLD
            elif case in other_helpers:
                shutil.copy2(other_helpers[case], helper)
                after = OLD
            elif case == "aliased Resources":
                kernel.parent.rename(app / "resource peer")
                kernel.parent.symlink_to(app / "resource peer", target_is_directory=True)
                after = OLD
            elif case.endswith(" kernel"):
                args[0] = bad[case.split()[0]]
                after = OLD
            elif case.endswith(" base"):
                args[1] = bad[case.split()[0]]
                after = (KERNEL, *OLD[1:])
            elif case == "directory at base destination":
                base.unlink()
                base.mkdir()
                after = (KERNEL, None, OLD[2])
            elif case == "aliased manifest":
                manifest.rename(app / "manifest peer")
                manifest.symlink_to(app / "manifest peer")
                after = (*expected[:2], OLD[2])

            good = case in ("fresh", "replace image aliases")
            run(command, [app, *args], status=0 if good else 1)
            if case == "directory at base destination":
                assert base.is_dir()
                base.rmdir()
            expect(app, after)
            if good:
                for path in (kernel, base, manifest):
                    assert stat.S_IMODE(path.stat().st_mode) == 0o644
                    assert not path.is_symlink() and path.stat().st_nlink == 1
            if case == "replace image aliases":
                assert (app / "kernel peer").read_bytes() == OLD[0]
                assert (app / "base peer").read_bytes() == OLD[1]
            if case == "aliased Resources":
                assert kernel.parent.is_symlink()
            if case == "aliased manifest":
                assert manifest.is_symlink()
                assert (app / "manifest peer").read_bytes() == OLD[2]
        print(f"PASS differential {case}")
    print(f"Worker manifest (96 bytes): {expected[2].hex()}")


def check_entry(root, signed, sources, release_image):
    # Stage in a miniature repo so cache probes cannot touch real build assets.
    repo = root / "entry"
    scripts = repo / "scripts"
    scripts.mkdir(parents=True)
    for name in ("stage-macos-worker-guest.sh", "macos-workspace-helper-seal.sh",
                 "macos-workspace-helper-seal.c", "macos-helper-runtime.sh",
                 "macos-helper-runtime.c", "macos-helper-digest.sh", "macos-helper-digest.c"):
        shutil.copy2(SCRIPTS / name, scripts / name)
    entitlements = repo / WORKER.entitlements.relative_to(ROOT)
    entitlements.parent.mkdir(parents=True)
    shutil.copy2(WORKER.entitlements, entitlements)
    shutil.copy2(WORKER.entitlements.with_name("worker_guest_layout.h"), entitlements.parent)
    builder = scripts / "build-macos-worker-guest-helper.sh"
    builder.write_text('#!/bin/sh\nset -eu\nmkdir -p "$(dirname "$1")"\ncp "$SIGNED_FIXTURE" "$1"\n')
    env = dict(os.environ, SIGNED_FIXTURE=str(signed), DUNLIN_WORKER_GUEST_KERNEL="",
               DUNLIN_WORKER_GUEST_RAMDISK="")
    entry = ["/bin/sh", "scripts/stage-macos-worker-guest.sh"]
    app = repo / "entry-resources"
    (scripts / "worker-guest").mkdir()
    shutil.copy2(SCRIPTS / "worker-guest/restore.py", scripts / "worker-guest")

    result = run(entry, [app], cwd=repo, env=env)
    assert b"not provisioned" in result.stdout and not app.exists()
    print("PASS entry optional missing cache")
    image = repo / "dist/macos/release-0.4.0/Dunlin-Copilot-0.4.0-arm64.dmg"
    image.parent.mkdir(parents=True)
    image.write_bytes(b"invalid image")
    result = run(entry, [app], cwd=repo, env=env, status=1)
    assert b"FAILED" in result.stdout and not app.exists()
    assert not (repo / "build/native-deps/worker-guest").exists()
    print("PASS corrupt release image rejected before mount and cache publication")
    latest = repo / "dist/macos/release-0.4.1/Dunlin-Copilot-0.4.1-arm64.dmg"
    latest.parent.mkdir(parents=True)
    latest.write_bytes(b"invalid replacement")
    result = run(entry, [app], cwd=repo, env=env, status=1)
    assert latest.name.encode() in result.stdout and b"FAILED" in result.stdout
    assert not app.exists() and not (repo / "build/native-deps/worker-guest").exists()
    print("PASS corrupt latest image rejected without fallback")
    overrides = {"DUNLIN_WORKER_GUEST_KERNEL": str(sources[0]),
                 "DUNLIN_WORKER_GUEST_RAMDISK": str(sources[1])}
    run(entry, [app], cwd=repo, env={**env, "DUNLIN_WORKER_GUEST_KERNEL": str(sources[0])}, status=2)
    assert not app.exists()
    print("PASS entry partial override before helper build")

    cache = repo / "build/native-deps/worker-guest"
    cache.mkdir(parents=True)
    pins = scripts / "worker-guest/default-assets.sha256"
    pins.parent.mkdir(exist_ok=True)
    pins.write_text("".join(f"{hashlib.sha256(data).hexdigest()}  {name}\n"
                            for name, data in (("kernel", KERNEL), ("initramfs.gz", BASE))))
    bundled = pins.with_name("bundled-assets.sha256")
    bundled.write_text("".join(f"{hashlib.sha256(data).hexdigest()}  {name}\n"
                               for name, data in zip(WORKER.image_names, (KERNEL, BASE))))
    (cache / "kernel").write_bytes(b"wrong content")
    (cache / "initramfs.gz").write_bytes(BASE)
    result = run(entry, [app], cwd=repo, env=env, status=1)
    assert b"FAILED" in result.stdout and not app.exists()
    print("PASS entry pinned cache SHA rejects corrupt kernel before helper build")
    expected = KERNEL, BASE, digest(signed.read_bytes(), KERNEL, BASE)
    run(entry, [app], cwd=repo, env={**env, **overrides})
    expect(app, expected)
    print("PASS entry explicit pair bypasses corrupt cache")
    (cache / "kernel").write_bytes(KERNEL)
    result = run(entry, [app], cwd=repo, env=env)
    assert b"kernel: OK" in result.stdout and b"initramfs.gz: OK" in result.stdout
    assert all(name.encode() + b": OK" in result.stdout for name in WORKER.image_names)
    expect(app, expected)
    print("PASS entry pinned cache pair stages after real SHA verification")
    bundled.write_text(bundled.read_text().replace(hashlib.sha256(BASE).hexdigest(), "0" * 64))
    result = run(entry, [app], cwd=repo, env=env, status=1)
    assert b"worker-guest-base.gz: FAILED" in result.stdout
    expect(app, expected)
    print("PASS entry rejects an unexpected sealed ramdisk even when the input cache matches")

    # 两组清单分别匹配整对文件。即使单个摘要均出现过，混合输入仍必须被拒绝。
    second = (b"other kernel", b"other ramdisk")
    bundled.write_text("".join(f"{hashlib.sha256(data).hexdigest()}  {name}\n"
                               for name, data in zip(WORKER.image_names, second)))
    check = [sys.executable, "-B", scripts / "worker-guest/restore.py", "--check-cache"]
    (cache / "kernel").write_bytes(second[0])
    run(check, [cache], status=1)
    (cache / "initramfs.gz").write_bytes(second[1])
    run(check, [cache])
    (cache / "kernel").unlink()
    run(entry, [app], cwd=repo, env=env, status=1)
    assert not (cache / "kernel").exists()
    expect(app, expected)
    print("PASS full pair required, mixed or incomplete cache rejected")

    if release_image is not None:
        # 只在独立测试树还原资源，绝不写入发布镜像或复用开发目录中的缓存。
        release = release_image.resolve(strict=True)
        assert release.name in (latest.name, image.name)
        shutil.rmtree(cache)
        latest.unlink()
        image.unlink()
        dest = latest if release.name == latest.name else image
        shutil.copyfile(release, dest)
        for pin in (pins, bundled):
            shutil.copyfile(SCRIPTS / "worker-guest" / pin.name, pin)
        result = run(entry, [app], cwd=repo, env=env)
        assert b"kernel: OK" in result.stdout and b"initramfs.gz: OK" in result.stdout
        assert all(name.encode() + b": OK" in result.stdout for name in WORKER.image_names)
        assert sorted(f.name for f in cache.parent.iterdir()) == [cache.name]
        for line in bundled.read_text().splitlines():
            expected_sha, filename = line.split()
            assert hashlib.sha256((app / "Contents/Resources" / filename).read_bytes()).hexdigest() == expected_sha
        dest.unlink()
        run(entry, [app], cwd=repo, env=env)
        run([sys.executable, "-B", ROOT / "tests/macos_worker_guest_archive.py"], [cache])
        print("PASS cold restore, signed helper staging, re-use without DMG and archive verification", dest.name)


def main():
    parser = argparse.ArgumentParser(allow_abbrev=False)
    parser.add_argument("--release-image", type=Path, help="在隔离目录中验证指定发布镜像的冷恢复")
    options = parser.parse_args()
    if not __debug__:
        parser.error("必须启用 Python 断言")
    with tempfile.TemporaryDirectory(prefix="macos-worker-image-stage-") as folder:
        root = Path(folder).resolve()
        source = root / "opaque.c"
        source.write_text("int main(void) { return 0; }\n")
        executable = root / "opaque"
        run(["xcrun", "clang", "-std=c11"], [source, "-o", executable])
        # 只构造含独立测试助手的普通资源目录，不制作或启动应用。
        fixture = root / "fixture-resources"
        signed = fixture / "Contents/Helpers" / WORKER.name
        signed.parent.mkdir(parents=True)
        shutil.copy2(executable, signed)
        sign(signed, WORKER.identifier, WORKER.entitlements)

        kernel, base = root / "kernel input", root / "base input"
        kernel.write_bytes(KERNEL)
        base.write_bytes(BASE)
        alias = root / "kernel input alias"
        alias.symlink_to(kernel)
        oversized = root / "oversized sparse input"
        with oversized.open("wb") as handle:
            handle.truncate(128 * 1024 * 1024 + 1)
        empty = root / "empty input"
        empty.touch()
        bad = {"missing": root / "absent input", "empty": empty, "oversized": oversized,
               "nonregular": root}
        unsigned = root / "unsigned helper"
        shutil.copy2(executable, unsigned)
        run(["/usr/bin/codesign", "--remove-signature"], [unsigned])
        other_helpers = {"unsigned helper": unsigned}
        runner = FIXTURE
        for case, identifier, entitlements, runtime in (
            ("wrong identifier", runner.identifier, WORKER.entitlements, True),
            ("wrong entitlements", WORKER.identifier, runner.entitlements, True),
            ("no runtime", WORKER.identifier, WORKER.entitlements, False),
        ):
            helper = root / case
            shutil.copy2(executable, helper)
            sign(helper, identifier, entitlements, runtime=runtime)
            other_helpers[case] = helper

        compare(root, fixture, (alias, base), bad, other_helpers)
        check_entry(root, signed, (alias, base), options.release_image)


if __name__ == "__main__":
    main()
