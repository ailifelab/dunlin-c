"""Check offline Make and DSH selection with an isolated dependency tree."""
from pathlib import Path
import os
import shutil
import subprocess
import sys
import tempfile

from macos_native_cache import INPUTS, REPO


def verify(root, source):
    for name in INPUTS + ["Makefile", "scripts/package-dsh-engine-assets.sh",
                          "scripts/macos-json-prefix.sh", "scripts/macos-json-release.c"]:
        target = root / name
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(REPO / name, target)
    prefix = root / "build/native-deps/macos26"
    shutil.copytree(source, prefix)
    (root / "probe.mk").write_text('probe:;@echo "$(DESKTOP_CFLAGS) $(DESKTOP_LIBS)"\n')
    (root / "tmp").mkdir()
    env = dict(os.environ, HOME=str(root), TMPDIR=str(root / "tmp"))
    env.pop("JSON_C_PREFIX", None)
    env.pop("MAKEFLAGS", None)
    # Observe the packer link without reading any product asset or running it.
    compiler = root / "show-args"
    compiler.write_text('#!/bin/sh\nprintf "%s\\n" "$@"\nexit 42\n')
    compiler.chmod(0o700)
    env["CC"] = str(compiler)

    def check(selected):
        e = dict(env, **({"JSON_C_PREFIX": str(selected)} if selected else {}))
        for command, code in [(["make", "-f", "Makefile", "-f", "probe.mk", "probe"], 0),
                              (["sh", "scripts/package-dsh-engine-assets.sh"], 42)]:
            p = subprocess.run(command, cwd=root, env=e, capture_output=True, text=True, timeout=30)
            if not selected and invalid:
                assert p.returncode != code and not p.stdout and "invalid" in p.stderr, p
            else:
                assert p.returncode == code, p
                for part in ("include", "lib/libjson-c.a"):
                    assert str((selected or prefix) / part) in p.stdout, p
        assert not list((root / "tmp").iterdir())

    invalid = False
    check(None)
    archive = prefix / "lib/libjson-c.a"
    archive.write_bytes(archive.read_bytes()[:-1])
    invalid = True
    check(None)
    check(source)
    subprocess.run(["make", "-n", "kernel"], cwd=root, env=env, check=True, capture_output=True)
    print("PASS Make and DSH use verified JSON, reject damaged cache and respect explicit prefix")


if __name__ == "__main__":
    assert sys.platform == "darwin"
    with tempfile.TemporaryDirectory(prefix="dunlin-json-") as tmp:
        verify(Path(tmp).resolve(), Path(sys.argv[1]).resolve(strict=True))
