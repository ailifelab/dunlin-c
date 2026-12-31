"""Use the native C transport with the actual helper from a standard Xcode build."""

import ctypes as c
import errno
import os
from pathlib import Path
import shutil
import re
import sys
import tempfile
import time

from macos_local_worktree_transaction import Callback, Limits, Result, Worktree
from macos_project_command_runner import absent

Cancelled = c.CFUNCTYPE(c.c_int, c.c_void_p)
Output = c.CFUNCTYPE(c.c_int, c.c_void_p, c.c_void_p, c.c_size_t)


class Command(c.Structure):
    _fields_ = [("supervisor", c.c_char_p), ("runner", c.c_char_p),
                ("argv", c.POINTER(c.c_char_p)), ("timeout_ms", c.c_uint),
                ("output_limit", c.c_size_t), ("cancelled", Cancelled),
                ("output", Output), ("context", c.c_void_p)]


def verify_worktree(lib, root, execute):
    transaction = lib.workspace_run_local_worktree
    transaction.argtypes = [c.POINTER(Worktree), c.POINTER(Limits), Callback, c.c_void_p, c.POINTER(Result)]
    transaction.restype = c.c_int

    def exercise(case, cancel):
        base = root / case
        workspace, job, recovery, gate, retry = (base / name for name in ("project", "job", "recovery", "gate", "retry"))
        for folder in (workspace, job, recovery, gate, retry):
            folder.mkdir(mode=0o700, parents=True)
        calls = []
        shell = 'printf valid > changed; exit 11' if not cancel else 'printf staged > changed; printf ready; /bin/sleep 10'

        @Callback
        def run(_, stage, exit_code):
            result, error, code, output = execute(("/bin/sh", "-c", shell), fd=stage,
                                                stop=lambda data: cancel and b"ready" in data)
            calls.append((result, output))
            exit_code[0] = code
            c.set_errno(error)
            return result

        def invoke(scratch):
            fds = [os.open(path, os.O_RDONLY | os.O_DIRECTORY) for path in (workspace, scratch, recovery, gate)]
            operation = (b"c" if cancel else b"a") * 64
            config = Worktree(*fds, os.fsencode(workspace), operation, 500)
            result = Result()
            try:
                status = transaction(c.byref(config), c.byref(Limits(65536, 256, 16, None, None)),
                                     run, None, c.byref(result))
                return status, c.get_errno(), result
            finally:
                for fd in fds[:3]:
                    os.close(fd)

        status, error, result = invoke(job)
        if cancel:
            assert (status, error, result.exit_code, calls) == (-1, errno.ECANCELED, -1, [(-1, b"ready")])
            assert not (workspace / "changed").exists()
            assert (job / "stage/changed").read_text() == "staged"
        else:
            assert (status, result.exit_code, result.publication.applied, calls) == (0, 11, 1, [(0, b"")])
            assert (workspace / "changed").read_text() == "valid"
        status, error, prior = invoke(retry)
        assert (status, error, len(calls)) == (-1, errno.EALREADY, 1)
        if not cancel:
            assert prior.publication.applied == 1

    exercise("settled", False)
    exercise("cancelled", True)
    print("PASS native transport fed the real worktree transaction: known result committed once, cancellation stayed private")


def main():
    root = Path(sys.argv[1]).resolve(strict=True)
    assert root.parent == Path.cwd() / "build/desktop"
    assert (root / "OWNER").read_text().strip() == "Owner Codex DEV-03 project command C transport"
    helper = root / ("xcode/Build/Products/Debug/Dunlin Copilot.app/Contents/Helpers/"
                     "Dunlin Project Command.app/Contents/MacOS")
    supervisor = helper / "dunlin-project-command-supervisor"
    runner = helper / "dunlin-project-command"
    lib = c.CDLL(root / "worktree-transport.dylib", use_errno=True)
    launch = lib.workspace_local_command_run
    launch.argtypes = [c.POINTER(Command), c.c_int, c.POINTER(c.c_int)]
    launch.restype = c.c_int
    run_root = Path(tempfile.mkdtemp(prefix="run-", dir=root))
    stage = run_root / "stage"
    stage.mkdir(mode=0o700)
    stage_fd = os.open(stage, os.O_RDONLY | os.O_DIRECTORY)

    def execute(args, *, cap=4096, timeout=5000, stop=lambda _: False,
                sink=True, supervisor_path=supervisor, fd=stage_fd):
        received = bytearray()

        @Cancelled
        def cancelled(_):
            return int(stop(received))

        @Output
        def output(_, data, length):
            received.extend(c.string_at(data, length))
            return int(sink)

        argv = (c.c_char_p * (len(args) + 1))(*(os.fsencode(arg) for arg in args))
        command = Command(os.fsencode(supervisor_path), os.fsencode(runner), argv, timeout, cap,
                          cancelled, output, None)
        code = c.c_int(999)
        started = time.monotonic()
        result = launch(c.byref(command), fd, c.byref(code))
        assert time.monotonic() - started < 5, args
        return result, c.get_errno() if result else 0, code.value, bytes(received)

    try:
        # 只给正在等待的真实子进程计时，核对两次心跳和已收集的合并输出。
        event = c.CFUNCTYPE(None, c.c_void_p, c.c_char_p, c.c_char_p, c.c_size_t)
        class Hooks(c.Structure):
            _fields_ = [("user", c.c_void_p), ("cancel", c.c_void_p), ("approve", c.c_void_p),
                        ("event", event), ("clock", c.c_void_p)]

        ticks = []
        @event
        def observe(_, kind, data, size):
            ticks.append((kind, data[:size]))

        observed = lib.workspace_local_command_run_observed
        observed.argtypes = launch.argtypes + [c.POINTER(Hooks)]
        observed.restype = c.c_int
        argv = (c.c_char_p * 4)(b"/bin/sh", b"-c", b"printf out; printf err >&2; /bin/sleep 11", None)
        command = Command(os.fsencode(supervisor), os.fsencode(runner), argv, 16000, 4096,
                          Cancelled(), Output(), None)
        code = c.c_int(-1)
        assert observed(c.byref(command), stage_fd, c.byref(code), c.byref(Hooks(event=observe))) == 0
        assert code.value == 0 and len(ticks) == 2, ticks
        for index, (kind, data) in enumerate(ticks, 1):
            match = re.fullmatch(rb"elapsed_ms=(\d+) output_bytes=6", data)
            assert kind == b"exec.progress" and match and int(match[1]) >= index * 5000, ticks
        print("PASS signed helper live progress", ticks)

        script = 'printf "out\\n"; printf "err\\n" >&2; printf fixture > marker; exit 19'
        assert execute(("/bin/sh", "-c", script)) == (0, 0, 19, b"out\nerr\n")
        assert (stage / "marker").read_text() == "fixture"
        print("PASS native transport delivered actual stdout/stderr and exact nonzero status in the bound stage")

        (stage / "fixture.js").write_text("const fixture = 1;\n")
        node = shutil.which("node")
        assert node and execute((node, "--check", "fixture.js")) == (0, 0, 0, b"")
        large = 'for n in 1 2 3 4 5 6 7 8; do /bin/dd if=/dev/zero bs=4096 count=8 2>/dev/null; done'
        assert execute(("/bin/sh", "-c", large), cap=11) == (0, 0, 0, bytes(11))
        print("PASS native transport ran actual Node and drained excess command output without blocking")

        waiting = '/bin/sleep 29 & printf "%s\\n" "$!"; wait'
        rc, error, code, output = execute(("/bin/sh", "-c", waiting), stop=lambda data: b"\n" in data)
        assert (rc, error, code) == (-1, errno.ECANCELED, -1)
        child = int(output)
        deadline = time.monotonic() + 2
        while not absent(child) and time.monotonic() < deadline:
            time.sleep(.02)
        assert absent(child)
        assert execute(("/bin/sh", "-c", "/bin/sleep 10"), timeout=250)[:3] == (-1, errno.ETIMEDOUT, -1)
        assert execute(("/bin/sh", "-c", "printf ready; /bin/sleep 10"), sink=False)[:3] == (-1, errno.EIO, -1)
        blocked = "/bin/sh", "-c", "printf forbidden > should-not-launch"
        assert execute(blocked, stop=lambda _: True)[:3] == (-1, errno.ECANCELED, -1)
        assert not (stage / "should-not-launch").exists()
        print("PASS cancellation, deadline and sink failure interrupted the native transport; in-group subprocess was reaped")

        assert execute(("/no-such-dunlin-fixture-executable",))[:3] == (-1, errno.ENOENT, -1)
        assert execute(blocked, fd=-1)[:3] == (-1, errno.EACCES, -1)
        fake = run_root / "malformed-supervisor"
        fake.write_text('#!/bin/sh\nprintf BAD >&6\n')
        fake.chmod(0o700)
        assert execute(blocked, supervisor_path=fake)[:3] == (-1, errno.EPROTO, -1)
        print("PASS actual launch refusal and invalid or incomplete settlement were never reported as completed")
        verify_worktree(lib, run_root, execute)
    finally:
        os.close(stage_fd)


if __name__ == "__main__":
    main()
