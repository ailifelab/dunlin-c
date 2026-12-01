"""Exercise the trust chain from a running app, including package tampering."""
import hashlib
from pathlib import Path
import shutil
import subprocess
import sys

from mac_workspace_runner import run


def main():
    app, broker, other, root, clang, sdk = map(Path, sys.argv[1:])
    helper = Path("Contents/Helpers/dunlin-workspace-runner")
    digest = Path("Contents/Resources/dunlin-workspace-runner.sha256")
    entry = Path("Contents/MacOS/stage-from-self")

    def prepare(bundle, parent, valid):
        parent.mkdir(mode=0o700)
        outcome = subprocess.run([bundle / entry, parent], capture_output=True, text=True)
        print(outcome.stdout + outcome.stderr, end="")
        runner = parent / helper.name
        if valid:
            assert outcome.returncode == 0 and outcome.stdout.strip() == str(runner)
            assert runner.read_bytes() == (app / helper).read_bytes()
        else:
            assert outcome.returncode == 1 and not outcome.stdout and not runner.exists()
        return runner

    job = root / "job"
    runner = prepare(app, job, True)
    stage = job / "stage"
    stage.mkdir(mode=0o700)
    (stage / "main.c").write_text("int main(void) { return 23; }\n")
    bookmark = subprocess.check_output([broker, stage])
    command = """
        set -eu
        export TMPDIR="$PWD"
        "$1" -isysroot "$2" main.c -o compiled
        rc=0
        ./compiled || rc=$?
        test "$rc" = 23
        if /usr/bin/touch "$3"; then exit 1; fi
        printf 'Child PID %s independently verified\n' "$$"
    """
    assert run(runner, stage, bookmark, root / "runner.log", "/bin/sh", "-c",
               command, "fixture", str(clang), str(sdk), str(runner)) == 0
    assert (stage / "compiled").exists()

    for name in ("swapped-helper", "forged-digest", "missing-digest", "symlink-digest", "symlink-helper"):
        altered = root / f"{name}.app"
        shutil.copytree(app, altered)
        if name == "swapped-helper":
            shutil.copyfile(other, altered / helper)
        elif name == "forged-digest":
            (altered / digest).write_bytes(hashlib.sha256(other.read_bytes()).digest())
            shutil.copyfile(other, altered / helper)
        elif name == "missing-digest":
            (altered / digest).unlink()
        else:
            alias = helper if name == "symlink-helper" else digest
            (altered / alias).unlink()
            (altered / alias).symlink_to(app / alias)
        prepare(altered, root / name, False)
        print(f"PASS: rejected {name}")
    print("PASS: running app authenticated a sealed digest and independently signed helper")


if __name__ == "__main__":
    main()
