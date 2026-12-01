"""Native acceptance for the separately signed workspace runner."""
import fcntl
import os
from pathlib import Path
import socket
import subprocess
import sys


def run(runner, directory, grant, output, executable, *arguments):
    read, write = os.pipe()
    pinned = os.open(directory, os.O_RDONLY | os.O_DIRECTORY)
    channel = fcntl.fcntl(read, fcntl.F_DUPFD_CLOEXEC, 10)
    cwd = fcntl.fcntl(pinned, fcntl.F_DUPFD_CLOEXEC, 10)
    sentinel = os.open(output, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
    inherited = fcntl.fcntl(sentinel, fcntl.F_DUPFD_CLOEXEC, 10)
    try:
        actions = [
            (os.POSIX_SPAWN_DUP2, sentinel, 1),
            (os.POSIX_SPAWN_DUP2, sentinel, 2),
            (os.POSIX_SPAWN_DUP2, channel, 3),
            (os.POSIX_SPAWN_DUP2, cwd, 4),
            (os.POSIX_SPAWN_DUP2, inherited, 9),
        ]
        pid = os.posix_spawn(runner, [runner, executable, *arguments],
                             {"DUNLIN_TEST_SECRET": "fake fixture"}, file_actions=actions)
    finally:
        for fd in (read, pinned, channel, cwd, sentinel, inherited):
            os.close(fd)
    try:
        with os.fdopen(write, "wb") as pipe:
            pipe.write(grant)
    except BrokenPipeError:
        pass
    _, status = os.waitpid(pid, 0)
    text = output.read_text()
    print(text, end="")
    if os.WIFEXITED(status) and os.WEXITSTATUS(status) == 0:
        assert f"Child PID {pid} independently verified" in text
    return os.waitstatus_to_exitcode(status)


def main():
    runner, broker, fixture, probe = map(Path, sys.argv[1:5])
    live = fixture / "live"
    stage = fixture / "stage"
    peer = live / "active"
    for path in (live, peer, stage):
        path.mkdir(mode=0o700)
    if sys.argv[5:] == ["--probe-in-bundle"]:
        staged_probe = probe
    else:
        assert not sys.argv[5:]
        staged_probe = stage / "probe"
        staged_probe.write_bytes(probe.read_bytes())
        staged_probe.chmod(0o700)
    output = fixture / "runner.log"

    def bookmark(directory):
        return subprocess.check_output([broker, directory])

    unsafe = fixture / "public"
    unsafe.mkdir(mode=0o755)
    unsafe.chmod(0o755)
    assert subprocess.run([broker, unsafe], stdout=subprocess.PIPE).returncode == 1
    seed = bookmark(stage)
    assert run(runner, stage, b"invalid", output, "/usr/bin/touch", "unwanted") == 126
    assert run(runner, stage, bookmark(live), output, "/usr/bin/touch", "unwanted") == 126
    assert run(runner, stage, b"x" * 65537, output, "/usr/bin/touch", "unwanted") == 126
    assert run(runner, stage, seed, output, "/no-such-executable") == 127
    assert not (stage / "unwanted").exists()
    assert not (live / "unwanted").exists()

    with socket.socket() as listener:
        listener.bind(("127.0.0.1", 0))
        listener.listen()
        with socket.create_connection(listener.getsockname()):
            control, _ = listener.accept()
            control.close()
        rc = run(runner, stage, seed, output, str(staged_probe), str(stage), str(live),
                 str(peer), str(listener.getsockname()[1]), "argument with spaces; literal")
        assert rc == 0, rc
        listener.settimeout(0.05)
        try:
            client, _ = listener.accept()
            client.close()
        except socket.timeout:
            pass
        else:
            raise AssertionError("runner child reached local listener")
    assert (stage / "generated").read_text() == "child fixture\n"
    assert not (live / "generated").exists()
    assert not (peer / "generated").exists()
    shell = """
        set -eu
        /usr/bin/touch from-shell
        if /usr/bin/touch "$1/from-shell"; then exit 1; fi
        printf 'Child PID %s independently verified descendant scope\n' "$$"
    """
    assert run(runner, stage, seed, output, "/bin/sh", "-c", shell, "fixture", str(peer)) == 0
    assert (stage / "from-shell").is_file()
    assert not (peer / "from-shell").exists()
    print("PASS: signed workspace runner grants, descriptor hygiene, argv and network")


if __name__ == "__main__":
    main()
