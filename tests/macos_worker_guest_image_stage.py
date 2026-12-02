"""Compare normal Worker guest image staging against the retained Python entry."""
import hashlib
import os
from pathlib import Path
import shutil
import stat
import subprocess
import sys
import tempfile

from macos_helper_runtime import WORKSPACE_HELPERS, sign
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
            app = root / f"{case} {index}.app"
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


def check_entry(root, signed, sources):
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
    builder = scripts / "build-macos-worker-guest-helper.sh"
    builder.write_text('#!/bin/sh\nset -eu\nmkdir -p "$(dirname "$1")"\ncp "$SIGNED_FIXTURE" "$1"\n')
    env = dict(os.environ, SIGNED_FIXTURE=str(signed), DUNLIN_WORKER_GUEST_KERNEL="",
               DUNLIN_WORKER_GUEST_RAMDISK="")
    entry = ["/bin/sh", "scripts/stage-macos-worker-guest.sh"]
    app = repo / "Entry.app"

    result = run(entry, [app], cwd=repo, env=env)
    assert b"not provisioned" in result.stdout and not app.exists()
    print("PASS entry optional missing cache")
    overrides = {"DUNLIN_WORKER_GUEST_KERNEL": str(sources[0]),
                 "DUNLIN_WORKER_GUEST_RAMDISK": str(sources[1])}
    run(entry, [app], cwd=repo, env={**env, "DUNLIN_WORKER_GUEST_KERNEL": str(sources[0])}, status=2)
    assert not app.exists()
    print("PASS entry partial override before helper build")

    cache = repo / "build/native-deps/worker-guest"
    cache.mkdir(parents=True)
    pins = scripts / "worker-guest/default-assets.sha256"
    pins.parent.mkdir()
    pins.write_text("".join(f"{hashlib.sha256(data).hexdigest()}  {name}\n"
                            for name, data in (("kernel", KERNEL), ("initramfs.gz", BASE))))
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
    expect(app, expected)
    print("PASS entry pinned cache pair stages after real SHA verification")


def main():
    with tempfile.TemporaryDirectory(prefix="macos-worker-image-stage-") as folder:
        root = Path(folder).resolve()
        source = root / "opaque.c"
        source.write_text("int main(void) { return 0; }\n")
        executable = root / "opaque"
        run(["xcrun", "clang", "-std=c11"], [source, "-o", executable])
        fixture = root / "Fixture.app"
        # Build a genuine ad hoc signed fixture. No executable helper is launched.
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
        runner = WORKSPACE_HELPERS[0]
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
        check_entry(root, signed, (alias, base))


if __name__ == "__main__":
    main()
