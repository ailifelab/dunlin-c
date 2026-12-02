"""Exercise the C worktree transaction with the real signed command helper."""
import ctypes as C
import errno
import fcntl
import os
from pathlib import Path
import subprocess
import sys

from macos_project_command_runner import Run, bookmark


class Worktree(C.Structure):
    _fields_ = [("workspace", C.c_int), ("job", C.c_int), ("recovery", C.c_int),
                ("gate", C.c_int), ("workspace_path", C.c_char_p), ("operation", C.c_char_p),
                ("lock_timeout_ms", C.c_uint)]


class Limits(C.Structure):
    _fields_ = [("bytes", C.c_uint64), ("entries", C.c_size_t), ("depth", C.c_size_t),
                ("cancelled", C.c_void_p), ("context", C.c_void_p)]


class Receipt(C.Structure):
    _fields_ = [("state", C.c_int)] + [(name, C.c_uint32) for name in
                                     ("steps", "applied", "unchanged", "uncertain", "unstarted")]


class Result(C.Structure):
    _fields_ = [("exit_code", C.c_int), ("publication", Receipt)]


class LaunchReceipt(C.Structure):
    _fields_ = [("state", C.c_int), ("job", C.c_ubyte * 16)]


Callback = C.CFUNCTYPE(C.c_int, C.c_void_p, C.c_int, C.POINTER(C.c_int), use_errno=True)


def main():
    root = Path(sys.argv[1]).resolve(strict=True)
    assert root.parent == Path.cwd() / "build/desktop" and root.name.startswith("project-command-hosttxn.")
    assert (root / "OWNER").read_text().strip() == "Owner Codex DEV-03 local command C transaction"
    lib = C.CDLL(root / "transaction.dylib", use_errno=True)
    transaction = lib.workspace_run_local_worktree
    transaction.argtypes = [C.POINTER(Worktree), C.POINTER(Limits), Callback, C.c_void_p, C.POINTER(Result)]
    transaction.restype = C.c_int
    inspect = lib.workspace_guest_operation_inspect
    inspect.argtypes = [C.c_int, C.c_char_p, C.POINTER(LaunchReceipt)]
    inspect.restype = C.c_int
    binaries = root / "supervisor", root / "Transaction Fixture.app/Contents/MacOS/dunlin-project-command"
    original = "owned baseline\n"
    operations = dict(success=b"a"*64, cancelled=b"b"*64, crash=b"c"*64, conflict=b"d"*64, alias=b"e"*64)

    def launch_state(case):
        journal = os.open(root / case / "journal", os.O_RDONLY | os.O_DIRECTORY)
        try:
            launch_result = LaunchReceipt()
            assert not inspect(journal, operations[case], C.byref(launch_result))
            return launch_result.state
        finally:
            os.close(journal)

    def prepare(case):
        owned = root / case
        for name in ("project", "job", "journal", "gate", "retry"):
            (owned / name).mkdir(mode=0o700, parents=True)
        (owned / "project/source.txt").write_text(original)
        return owned

    def run(case, attempt="job", dispatch=True, gate_name="gate"):
        owned = root / case
        project, job, recovery, gate = [owned / name for name in ("project", attempt, "journal", gate_name)]
        flags = os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW | os.O_CLOEXEC
        fds = [os.open(path, flags) for path in (project, job, recovery, gate)]
        settings = Worktree(*fds, os.fsencode(project), operations[case], 500)
        result, errors = Result(), []
        calls = 0

        @Callback
        def launch(_, fd, status):
            nonlocal calls
            calls += 1
            try:
                assert dispatch, "a reserved operation dispatched again"
                pinned = job / "stage"
                assert os.path.samestat(os.fstat(fd), pinned.stat())
                assert (recovery / ("start-" + operations[case].decode())).stat().st_size > 0
                assert launch_state(case) == 1
                assert (job / "baseline/source.txt").read_text() == (pinned / "source.txt").read_text() == original
                assert not (project / "receipt.txt").exists()
                assert not (pinned / "peer").exists()
                if case == "cancelled":
                    command = 'printf stage > receipt.txt; printf "ready\\n"; /bin/sleep 10'
                    with Run(binaries, pinned, bookmark(pinned), ("/bin/sh", "-c", command)) as run:
                        run.frame(1, 0)
                        assert run.line() == b"ready\n"
                        run.cancel()
                        run.frame(3, 0)
                        run.finish(125)
                    C.set_errno(errno.ECANCELED)
                    return -1
                command = 'printf "owned result\\n" > receipt.txt; printf "command change\\n" > source.txt; exit 7'
                with Run(binaries, pinned, bookmark(pinned), ("/bin/sh", "-c", command)) as run:
                    run.frame(1, 0)
                    run.frame(2, 7)
                    run.finish(0)
                if case == "crash":
                    os._exit(73)
                if case == "conflict":
                    (project / "source.txt").write_text("external editor\n")
                status[0] = 7
                return 0
            except Exception as error:
                errors.append(repr(error))
                C.set_errno(errno.EIO)
                return -1

        try:
            rc = transaction(C.byref(settings), C.byref(Limits(65536, 256, 16, None, None)),
                             launch, None, C.byref(result))
            error = C.get_errno()
            assert not errors, errors
            return rc, error, calls, result
        finally:
            for fd in fds[:3]:
                os.close(fd)
            try:
                os.fstat(fds[3])
            except OSError as error:
                assert error.errno == errno.EBADF
            else:
                raise AssertionError("workspace transaction did not consume the registry gate")

    if len(sys.argv) == 3:
        assert sys.argv[2] == "--crash"
        run("crash")
        raise AssertionError("fixture did not reach the exit after actual command settlement")

    owned = prepare("alias")
    rc, error, calls, _ = run("alias", gate_name="project", dispatch=False)
    assert (rc, error, calls) == (-1, errno.EACCES, 0)
    assert not list((owned / "job").iterdir()) and not list((owned / "journal").iterdir())
    print("PASS a registry gate alias was rejected before lock acquisition or dispatch")

    owned = prepare("success")
    peer = owned / "project/peer"
    peer.mkdir()
    (peer / "private.txt").write_text("private other project\n")
    identity = peer.stat()
    record = owned / "gate" / f"r-{identity.st_dev:x}-{identity.st_ino:x}"
    with record.open("w+") as registered:
        record.chmod(0o600)
        registered.write(str(peer))
        registered.flush()
        fcntl.flock(registered, fcntl.LOCK_SH)
        rc, _, calls, result = run("success")
    assert (rc, calls, result.exit_code, result.publication.state, result.publication.applied) == (0, 1, 7, 2, 2)
    assert (owned / "project/receipt.txt").read_text() == "owned result\n"
    assert (owned / "project/source.txt").read_text() == "command change\n"
    assert (peer / "private.txt").read_text() == "private other project\n"
    assert launch_state("success") == 2
    rc, error, calls, prior = run("success", "retry", False)
    assert (rc, error, calls, prior.publication.state, prior.publication.applied) == (-1, errno.EALREADY, 0, 2, 2)
    print("PASS nonzero command committed once, excluded the registered peer, and returned the original batch on retry")

    owned = prepare("cancelled")
    rc, error, calls, result = run("cancelled")
    assert (rc, error, calls, result.exit_code) == (-1, errno.ECANCELED, 1, -1)
    assert (owned / "job/stage/receipt.txt").read_text() == "stage"
    assert not (owned / "project/receipt.txt").exists()
    assert (owned / "project/source.txt").read_text() == original
    assert launch_state("cancelled") == 3
    rc, error, calls, _ = run("cancelled", "retry", False)
    assert (rc, error, calls) == (-1, errno.EALREADY, 0)
    print("PASS actual cancellation preserved only unpublished staged bytes and refused redispatch")

    owned = prepare("conflict")
    rc, error, calls, result = run("conflict")
    assert (rc, error, calls, result.exit_code) == (-1, errno.ESTALE, 1, 7)
    assert not (owned / "project/receipt.txt").exists()
    assert (owned / "project/source.txt").read_text() == "external editor\n"
    assert launch_state("conflict") == 2
    print("PASS an external edit defeated publication without changing any other file")

    owned = prepare("crash")
    child = subprocess.run([sys.executable, "-B", __file__, root, "--crash"], check=False, timeout=20)
    assert child.returncode == 73
    assert (owned / "job/stage/receipt.txt").read_text() == "owned result\n"
    assert not (owned / "project/receipt.txt").exists()
    assert (owned / "project/source.txt").read_text() == original
    assert launch_state("crash") == 4
    rc, error, calls, _ = run("crash", "retry", False)
    assert (rc, error, calls) == (-1, errno.EALREADY, 0)
    print("PASS owner exit after actual command settlement did not publish or redispatch on reopen")


if __name__ == "__main__":
    assert sys.platform == "darwin"
    main()
