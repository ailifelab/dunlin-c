"""Verify a sealed runner copied beside a job's writable workspace."""
import os
from pathlib import Path
import shutil
import subprocess
import sys

from mac_workspace_runner import run


def main():
    source, broker, root, clang, sdk = map(Path, sys.argv[1:])
    job = root / "job"
    stage = job / "stage"
    unrelated = root / "unrelated"
    for directory in (job, stage, unrelated):
        directory.mkdir(mode=0o700)
    runner = job / source.name
    shutil.copyfile(source, runner)
    runner.chmod(0o500)
    subprocess.run(["codesign", "--verify", "--strict", runner], check=True)
    original = source.read_bytes()
    assert runner.read_bytes() == original
    sentinel = root / "outside"
    sentinel.write_text("outside\n")
    output = root / "runner.log"
    program = stage / "main.c"
    program.write_text("int main(void) { return 23; }\n")
    shell = """
        set -eu
        export TMPDIR="$PWD"
        "$1" -isysroot "$2" main.c -o compiled
        rc=0
        ./compiled || rc=$?
        test "$rc" = 23
        if /usr/bin/touch "$3/forbidden" || /usr/bin/touch "$4" || /usr/bin/touch "$5"; then
            exit 1
        fi
        printf 'Child PID %s independently verified compiler and runner protection\n' "$$"
    """
    before = os.stat(sentinel)
    bookmark = subprocess.check_output([broker, stage])
    assert run(runner, stage, bookmark, output, "/bin/sh", "-c", shell, "fixture",
               str(clang), str(sdk), str(job), str(runner), str(sentinel)) == 0
    assert runner.read_bytes() == original and not (job / "forbidden").exists()
    assert sentinel.stat().st_mtime_ns == before.st_mtime_ns
    copied = unrelated / "compiled"
    shutil.copyfile(stage / "compiled", copied)
    copied.chmod(0o700)
    unrelated_grant = subprocess.check_output([broker, unrelated])
    assert run(runner, unrelated, unrelated_grant, output, str(copied)) == 126
    print("PASS: task-local native build and execution, write confinement, unrelated executable denial")


if __name__ == "__main__":
    main()
