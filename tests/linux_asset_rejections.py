"""Use private synthetic assets to exercise staging failure paths."""
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

tool, arch = sys.argv[1:]
machine = {"arm64": 183, "x64": 62}[arch]
with tempfile.TemporaryDirectory() as folder:
    root = Path(folder)
    source, output = root / "input", root / "output"
    relative = "toolchain/node_modules/@esbuild/linux-{}/bin/esbuild".format(arch)
    esbuild = source / relative
    esbuild.parent.mkdir(parents=True)
    elf = bytearray(64)
    elf[:6] = b"\x7fELF\x02\x01"
    elf[18] = machine
    esbuild.write_bytes(elf)

    def item(path, data):
        return dict(path=path, sha256=hashlib.sha256(data).hexdigest())

    executable = item(relative, elf)

    def write_manifest(*files):
        record = dict(protocol="dunlin.dsh.assets", node="26.13.0", files=files)
        (source / "assets.json").write_text(json.dumps(record))

    def check(message=None, destination=output):
        result = subprocess.run([tool, str(source), str(destination), arch],
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT, universal_newlines=True)
        assert result.returncode == (1 if message else 0), result.stdout
        if message:
            assert message in result.stdout, result.stdout

    write_manifest(executable)
    check()
    stable = (output / "assets.json").read_bytes()
    write_manifest(executable, executable)
    check("Invalid asset path")
    for name in ("../escape", "/escape", "a/../b", "a//b", "a/./b"):
        write_manifest(executable, item(name, b""))
        check("Invalid asset path")
    write_manifest()
    check("Target esbuild missing")
    write_manifest(executable)
    esbuild.write_bytes(b"mismatch")
    check("checksum mismatch")
    for invalid, message in ((bytes(elf[:18]) + b"\xff\x00", "Foreign ELF"),
                             (b"plain text", "must be a Linux ELF")):
        esbuild.write_bytes(invalid)
        write_manifest(item(relative, invalid))
        check(message)
    esbuild.write_bytes(elf)
    extra = source / "foreign"
    for foreign in (b"MZ\x00\x00", b"\xcf\xfa\xed\xfe"):
        extra.write_bytes(foreign)
        write_manifest(executable, item(extra.name, foreign))
        check("Non-Linux executable")
    extra.unlink()
    write_manifest(executable)
    esbuild.unlink()
    esbuild.symlink_to(output / relative)
    check("ordinary file")
    esbuild.unlink()
    esbuild.write_bytes(elf)
    foreign = root / "outside"
    foreign.mkdir()
    (output / "alias").symlink_to(foreign)
    check("Stale files")
    (output / "alias").unlink()
    alias = root / "alias"
    alias.symlink_to(output)
    check("Invalid asset directory", alias)
    check("must be separate", source)
    borrowed = root / "linked-esbuild"
    os.link(output / relative, borrowed)
    borrowed.write_bytes(b"old executable")
    command = [tool, str(source), str(output), arch]
    with subprocess.Popen(command, stdout=subprocess.PIPE) as first, \
         subprocess.Popen(command, stdout=subprocess.PIPE) as second:
        for process in (first, second):
            observed, _ = process.communicate(timeout=10)
            assert process.returncode == 0, observed
    assert borrowed.read_bytes() == b"old executable"
    os.link(output / "assets.json", root / "manifest-link")
    check("Invalid destination asset")
    assert (output / "assets.json").read_bytes() == stable
    assert (output / relative).read_bytes() == elf
    assert not list(foreign.iterdir()) and not list(output.rglob(".dunlin-asset-*"))
print("PASS malformed and foreign input refusal, aliases, concurrent refresh and hard-link-safe replacement")
