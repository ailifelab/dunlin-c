#!/usr/bin/env python3
"""Compare the macOS C11 generator against the previous Python manifest code."""

import argparse
from difflib import unified_diff
import hashlib
from itertools import islice
import json
import os
from pathlib import Path
import resource
import signal
import stat
import subprocess
import tempfile


PIN = Path(__file__).resolve().parents[1] / "compat/dsh/pin.json"
IDENTITY = {
    "protocol": "dunlin.dsh.assets",
    "commit": json.loads(PIN.read_text())["commit"],
    "compiler": "esbuild@0.28.2",
    "node": "26.13.0",
}


def legacy(tree):
    files = [
        {"path": str(p.relative_to(tree)), "sha256": hashlib.sha256(p.read_bytes()).hexdigest()}
        for p in sorted(tree.rglob("*"))
        if p.is_file() and p.name not in ("assets.json", ".DS_Store")
    ]
    return (json.dumps(dict(IDENTITY, files=files), indent=2) + "\n").encode()


def limit_output():
    signal.signal(signal.SIGXFSZ, signal.SIG_IGN)
    resource.setrlimit(resource.RLIMIT_FSIZE, (128, 128))


def interrupt_output():
    signal.signal(signal.SIGXFSZ, signal.SIG_DFL)
    resource.setrlimit(resource.RLIMIT_CORE, (0, 0))
    resource.setrlimit(resource.RLIMIT_FSIZE, (128, 128))


def run(tool, tree, output, before_exec=None):
    return subprocess.run(
        [tool, tree, output, IDENTITY["commit"], IDENTITY["compiler"], IDENTITY["node"]],
        capture_output=True, text=True, timeout=60, preexec_fn=before_exec,
    )


def compare(tool, tree, output, label):
    expected = legacy(tree)
    result = run(tool, tree, output)
    assert result.returncode == 0, result.stderr
    actual = output.read_bytes()
    if actual != expected:
        diff = unified_diff(expected.decode().splitlines(), actual.decode().splitlines(),
                            fromfile="Python", tofile="C", lineterm="")
        raise AssertionError(f"{label}: output differs from pathlib/json.dumps\n" +
                             "\n".join(islice(diff, 50)))
    assert not list(output.parent.glob("assets.json.*"))
    count = len(json.loads(actual)["files"])
    print(f"{label}: {count} files, {len(actual)} bytes, sha256={hashlib.sha256(actual).hexdigest()}")
    return actual


def rejected(tool, tree, output, path, before_exec=None):
    original = output.read_bytes()
    result = run(tool, tree, output, before_exec)
    assert result.returncode == 1, result
    assert str(path) in result.stderr, result.stderr
    assert output.read_bytes() == original, "failure replaced the previous manifest"
    assert not list(tree.parent.glob(".dunlin-dsh-manifest.*")), "failure left temporary output"
    print(f"Preserved manifest on failure at {path.name!r}: {result.stderr.strip()!r}")


def synthetic(tool, tree):
    tree.mkdir()
    output = tree / "assets.json"
    empty = compare(tool, tree, output, "empty")
    assert b'"files": []\n' in empty
    output.chmod(0o640)
    files = [
        "a/x", "a/é", "a-z", "a!/q", "a!/r", "A-file", "empty", "😀",
        '\ufeff雪💡-e\u0301-é', 'quote"\\\b\f\n\r\t\x01\x7f',
        ".DS_Store", "a/.DS_Store", "a/assets.json",
        "b/.DS_Store/child", "c/assets.json/child", "z-large",
    ]
    for name in files:
        path = tree / name
        path.parent.mkdir(parents=True, exist_ok=True)
        data = b"" if name == "empty" else name.encode()
        path.write_bytes(data * (20000 if name == "z-large" else 1))
    os.link(tree / "a-z", tree / "hardlink")
    actual = compare(tool, tree, output, "synthetic")
    assert stat.S_IMODE(output.stat().st_mode) == 0o640
    assert actual.index(b'"a/x"') < actual.index(b'"a!/q"') < actual.index(b'"a-z"')
    assert b"\\ud83d\\ude00" in actual and b"\\u0001" in actual and b"\\u007f" in actual
    assert compare(tool, tree, output, "synthetic repeat") == actual

    killed = run(tool, tree, output, interrupt_output)
    assert killed.returncode == -signal.SIGXFSZ, killed
    assert output.read_bytes() == actual
    assert not list(tree.glob("assets.json.*")) and not list(tree.glob(".dunlin-dsh-manifest.*")), (
        "an interrupted manifest became an asset"
    )
    [interrupted] = tree.parent.glob(".dunlin-dsh-manifest.*")
    assert interrupted.stat().st_size == 128
    assert compare(tool, tree, output, "synthetic after interruption") == actual
    interrupted.unlink()
    print("Preserved inventory when rerunning with an interrupted manifest")

    other = tree.parent / "outside"
    other.mkdir()
    (other / "file").write_bytes(b"outside bytes")
    alias = tree / "z-alias"
    for target in (other / "file", other, other / "missing"):
        alias.symlink_to(target)
        paths = {item["path"] for item in json.loads(legacy(tree))["files"]}
        followed = alias.name in paths
        assert followed == target.is_file()
        assert f"{alias.name}/file" not in paths
        print(f"Legacy symlink to {target.name!r}: listed={followed}, directory not traversed")
        rejected(tool, tree, output, alias)
        alias.unlink()
    os.mkfifo(alias)
    rejected(tool, tree, output, alias)
    alias.unlink()

    unreadable = tree / "zz-unreadable"
    unreadable.touch(mode=0)
    rejected(tool, tree, output, unreadable)
    unreadable.unlink()
    rejected(tool, tree, output, output, limit_output)
    os.chflags(output, stat.UF_IMMUTABLE)
    try:
        rejected(tool, tree, output, output)
    finally:
        os.chflags(output, 0)

    output.unlink()
    output.symlink_to(other / "file")
    rejected(tool, tree, output, output)
    assert output.is_symlink() and (other / "file").read_bytes() == b"outside bytes"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("generator", type=Path)
    parser.add_argument("--tree", action="append", type=Path, default=[],
                        help="compare an existing asset tree read-only, including its published manifest")
    args = parser.parse_args()
    tool = args.generator.resolve(strict=True)
    with tempfile.TemporaryDirectory(prefix="macos-dsh-manifest-") as scratch:
        root = Path(scratch).resolve()
        synthetic(tool, root / "assets")
        for tree in args.tree:
            tree = tree.resolve(strict=True)
            links = [path for path in tree.rglob("*") if path.is_symlink()]
            assert not links, links
            output = root / "assets.json"
            actual = compare(tool, tree, output, str(tree))
            assert (tree / "assets.json").read_bytes() == actual, "published bytes differ"
            print("Verified existing published manifest and zero symlinks")


if __name__ == "__main__":
    main()
