"""Observe leader settlement separately from detached process lifetime."""
from pathlib import Path
import shutil
import subprocess
import sys
import time


def main():
    entry, probe, root = map(Path, sys.argv[1:])

    def stage(name):
        job = root / name
        job.mkdir(mode=0o700)
        work = job / "stage"
        work.mkdir(mode=0o700)
        return job, work

    job, work = stage("ordinary")
    script = """
        set -eu
        IFS= read -r line
        test "$line" = "stdin fixture"
        test "$1" = "argument with spaces; literal"
        test -z "${DUNLIN_TEST_SECRET+x}"
        test ! -e /dev/fd/9
        /usr/bin/touch cwd-proof
        exit 23
    """
    result = subprocess.run([entry, job, "/bin/sh", "-c", script,
                             "fixture", "argument with spaces; literal"],
                            input="stdin fixture\n", text=True, timeout=10)
    assert result.returncode == 23 and (work / "cwd-proof").is_file()
    print("PASS: authenticated launch, stdin, pinned cwd, argv, descriptor and environment hygiene",
          flush=True)

    for mode in ("same-group", "detached"):
        job, work = stage(mode)
        binary = work / "session-probe"
        shutil.copyfile(probe, binary)
        binary.chmod(0o700)
        result = subprocess.run([entry, job, binary, mode], timeout=10)
        marker = work / "late-output"
        assert result.returncode == 0 and not marker.exists()
        (work / "after-leader").touch()
        deadline = time.monotonic() + 1
        while not marker.exists() and time.monotonic() < deadline:
            time.sleep(0.01)
        if mode == "detached":
            assert marker.read_text() == "descendant wrote after group cleanup\n"
            print("REPRODUCED: new-session descendant wrote after leader settlement")
        else:
            assert not marker.exists()
            print("PASS: original-group descendant did not write after leader settlement")


if __name__ == "__main__":
    main()
