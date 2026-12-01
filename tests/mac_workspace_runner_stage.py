"""Test the authenticated runner copy and launch against the native sandbox."""
import hashlib
from pathlib import Path
import stat
import subprocess
import sys

from mac_workspace_runner import run


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def main():
    stage_tool, broker, signed, wrong, unsigned, root, clang, sdk = map(Path, sys.argv[1:])
    job = root / "job"
    job.mkdir(mode=0o700)
    runner = job / "dunlin-workspace-runner"
    expected = sha(signed)

    def prepare(source, digest, valid=False):
        process = subprocess.run([stage_tool, source, job, digest], capture_output=True, text=True)
        print(process.stdout + process.stderr, end="")
        if valid:
            assert process.returncode == 0 and process.stdout.strip() == str(runner)
        else:
            assert process.returncode == 1 and not process.stdout

    prepare(signed, "00" * 32)
    assert not runner.exists()
    prepare(wrong, sha(wrong))
    assert not runner.exists()
    prepare(unsigned, sha(unsigned))
    assert not runner.exists()
    job.chmod(0o750)
    prepare(signed, expected)
    assert not runner.exists()
    job.chmod(0o700)
    subprocess.run(["chmod", "+a", "everyone allow search,add_file", job], check=True)
    prepare(signed, expected)
    assert not runner.exists()
    subprocess.run(["chmod", "-N", job], check=True)

    outside = root / "outside"
    outside.write_text("preserve\n")
    runner.symlink_to(outside)
    prepare(signed, expected)
    assert runner.is_symlink() and outside.read_text() == "preserve\n"
    runner.unlink()
    runner.write_text("existing\n")
    prepare(signed, expected)
    assert runner.read_text() == "existing\n"
    runner.unlink()

    prepare(signed, expected, valid=True)
    assert sha(runner) == expected and stat.S_IMODE(runner.stat().st_mode) == 0o500
    prepare(signed, expected)
    assert sha(runner) == expected

    stage = job / "stage"
    stage.mkdir(mode=0o700)
    (stage / "main.c").write_text("int main(void) { return 23; }\n")
    bookmark = subprocess.check_output([broker, stage])
    command = """
        set -eu
        export TMPDIR="$PWD"
        "$1" -isysroot "$2" main.c -o compiled
        result=0
        ./compiled || result=$?
        test "$result" = 23
        if /usr/bin/touch "$3/forbidden" || /usr/bin/touch "$4" || /usr/bin/touch "$5"; then
            exit 1
        fi
        printf 'Child PID %s independently verified staging and execution\n' "$$"
    """
    assert run(runner, stage, bookmark, root / "runner.log", "/bin/sh", "-c", command,
               "fixture", str(clang), str(sdk), str(job), str(runner), str(outside)) == 0
    assert sha(runner) == expected and not (job / "forbidden").exists()
    assert outside.read_text() == "preserve\n"
    print("PASS: authenticated runner copy, fail-closed admission and native workspace execution")


if __name__ == "__main__":
    main()
