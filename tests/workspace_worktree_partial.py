#!/usr/bin/env python3
"""workspace_inputs 选区工作树向已有 live 目录写入新文件并完成发布。"""
import ctypes as C
import os
import sys
import tempfile
from pathlib import Path

lib = C.CDLL(str(Path(sys.argv[1]).resolve(strict=True)), use_errno=True)
P, I, S = C.c_void_p, C.c_int, C.c_char_p


class Worktree(C.Structure):
    _fields_ = [("workspace", I), ("job", I), ("recovery", I), ("gate", I),
                ("workspace_path", S), ("operation", S), ("lock_timeout_ms", C.c_uint),
                ("inputs", C.POINTER(S))]


class Limits(C.Structure):
    _fields_ = [("bytes", C.c_uint64), ("entries", C.c_size_t), ("depth", C.c_size_t),
                ("cancelled", P), ("context", P)]


class Receipt(C.Structure):
    _fields_ = [("state", I), ("steps", C.c_uint32), ("applied", C.c_uint32),
                ("unchanged", C.c_uint32), ("uncertain", C.c_uint32), ("unstarted", C.c_uint32)]


class Result(C.Structure):
    _fields_ = [("exit_code", I), ("publication", Receipt)]


Callback = C.CFUNCTYPE(C.c_int, P, I, C.POINTER(I), use_errno=True)
lib.workspace_run_local_worktree_checked.argtypes = [
    C.POINTER(Worktree), C.POINTER(Limits), Callback, P, C.POINTER(Result), C.POINTER(I)]
lib.workspace_run_local_worktree_checked.restype = I

with tempfile.TemporaryDirectory(prefix="workspace-worktree-partial-") as temporary:
    root = Path(temporary)
    live, job, recovery, gate = [root / name for name in ("live", "job", "recovery", "gate")]
    for path in (live, job, recovery, gate):
        path.mkdir(mode=0o700)
    (live / "input.txt").write_text("before")
    (live / ".tmp").mkdir(mode=0o700)
    (live / ".tmp/old.txt").write_text("old")
    flags = os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW | os.O_CLOEXEC
    fds = [os.open(path, flags) for path in (live, job, recovery, gate)]
    calls = []

    @Callback
    def run(_, stage, code):
        try:
            try:
                os.mkdir(".tmp", 0o700, dir_fd=stage)
            except FileExistsError:
                pass
            for name, content in ((".tmp/new.txt", b"new"), (".tmp/old.txt", b"updated")):
                fd = os.open(name, os.O_WRONLY | os.O_CREAT | os.O_TRUNC | os.O_NOFOLLOW,
                             0o600, dir_fd=stage)
                os.write(fd, content)
                os.close(fd)
            code[0] = 0
            calls.append(stage)
            return 0
        except OSError as error:
            calls.append(repr(error))
            return -1

    inputs = (S * 2)(b"input.txt", None)
    worktree = Worktree(fds[0], fds[1], fds[2], fds[3], os.fsencode(live),
                        b"b" * 64, 500, inputs)
    limits = Limits(1 << 20, 1024, 16, None, None)
    result, snapshot_error = Result(), I()
    try:
        rc = lib.workspace_run_local_worktree_checked(
            C.byref(worktree), C.byref(limits), run, None, C.byref(result), C.byref(snapshot_error))
        error = C.get_errno()
        assert rc == 0 and error == 0 and calls, (rc, error, calls, snapshot_error.value)
        assert result.exit_code == 0 and result.publication.state == 2 and result.publication.applied == 2, (
            result.exit_code, result.publication.state, result.publication.applied)
        assert (live / ".tmp/new.txt").read_text() == "new"
        assert (live / ".tmp/old.txt").read_text() == "updated"
        assert (live / "input.txt").read_text() == "before"
        print("PASS selected worktree published a new file into an existing live .tmp directory", flush=True)
    finally:
        for fd in fds:
            try:
                os.close(fd)
            except OSError as close_error:
                assert close_error.errno == 9  # registry gate 在事务开始后即被消费
