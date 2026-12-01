"""Exercise installation preparation against a real competing directory lease."""

import fcntl
from pathlib import Path
import os
import subprocess
import sys
import tempfile


installer, restore_image, scratch = map(Path, sys.argv[1:])
assert installer.is_absolute() and restore_image.is_absolute() and scratch.is_absolute()
with tempfile.TemporaryDirectory(dir=scratch) as directory:
    state = Path(directory) / "state"
    state.mkdir(mode=0o700)
    command = [
        str(installer), "--prepare", str(restore_image), str(state), "68719476736"
    ]
    lease = os.open(state, os.O_RDONLY | os.O_DIRECTORY)
    try:
        fcntl.flock(lease, fcntl.LOCK_EX | fcntl.LOCK_NB)
        result = subprocess.run(command, capture_output=True, text=True, timeout=120)
        print("Contended preparation:", result.returncode, result.stdout, result.stderr, flush=True)
        assert result.returncode == 1 and "already in use" in result.stderr
        assert not tuple(state.iterdir())
    finally:
        os.close(lease)

    result = subprocess.run(command, capture_output=True, text=True, timeout=120)
    print("Preparation after lease release:", result.returncode, result.stdout, result.stderr)
    assert result.returncode == 0 and "Prepared restore" in result.stdout
    assert {path.name for path in state.iterdir()} == {
        "disk.img", "auxiliary.img", "hardware-model", "machine-identifier"
    }
    assert (state / "disk.img").stat().st_size == 68719476736
    print("PASS installation lease blocks contended creation and allows preparation after release")
