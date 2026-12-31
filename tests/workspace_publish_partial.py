#!/usr/bin/env python3
"""Partially selected workspace_inputs 快照可向 live 已有目录发布新文件，但不覆盖已有文件。"""
import ctypes as C
import errno
import os
import sys
import tempfile
from pathlib import Path

lib = C.CDLL(str(Path(sys.argv[1]).resolve(strict=True)), use_errno=True)
P, I, S = C.c_void_p, C.c_int, C.c_char_p


class Limits(C.Structure):
    _fields_ = [("bytes", C.c_uint64), ("entries", C.c_size_t), ("depth", C.c_size_t),
                ("cancelled", P), ("context", P)]


class Sealed(C.Structure):
    _fields_ = [("workspace", I), ("baseline", I), ("sealed", I), ("recovery", I),
                ("peers", C.POINTER(I)), ("peer_count", C.c_size_t),
                ("operation", S), ("workspace_path", S), ("partial_baseline", I)]


class Receipt(C.Structure):
    _fields_ = [("state", I), ("steps", C.c_uint32), ("applied", C.c_uint32),
                ("unchanged", C.c_uint32), ("uncertain", C.c_uint32), ("unstarted", C.c_uint32)]


for name, args in (
    ("workspace_snapshot_copy_inputs", [I, I, P, C.c_size_t, C.POINTER(Limits), C.POINTER(S)]),
    ("workspace_snapshot_copy", [I, I, P, C.c_size_t, C.POINTER(Limits)]),
    ("workspace_publish_sealed_worktree", [C.POINTER(Sealed), C.POINTER(Limits), C.POINTER(Receipt)]),
):
    method = getattr(lib, name)
    method.argtypes, method.restype = args, I


def open_dir(path):
    return os.open(path, os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW)


def case(root, partial, overwrite):
    root.mkdir(mode=0o700)
    live, base, sealed, recovery = [root / name for name in ("live", "baseline", "sealed", "recovery")]
    for path in (live, base, sealed, recovery):
        path.mkdir(mode=0o700)
    (live / "input.txt").write_text("before")
    (live / ".tmp").mkdir(mode=0o700)
    (live / ".tmp/old.txt").write_text("old")
    flags = os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW
    fds = [os.open(path, flags) for path in (live, base, sealed, recovery)]
    limits = Limits(1 << 20, 1024, 16, None, None)
    inputs = (S * 2)(b"input.txt", None)
    try:
        assert lib.workspace_snapshot_copy_inputs(fds[0], fds[1], None, 0, C.byref(limits), inputs) == 0
        assert not (base / ".tmp").exists()
        assert lib.workspace_snapshot_copy(fds[1], fds[2], None, 0, C.byref(limits)) == 0
        (sealed / "input.txt").write_text("after")
        (sealed / ".tmp").mkdir(mode=0o700)
        target = ".tmp/old.txt" if overwrite else ".tmp/new.txt"
        (sealed / target).write_text("overwrite" if overwrite else "new")
        request = Sealed(fds[0], fds[1], fds[2], fds[3], None, 0,
                         b"a" * 64, os.fsencode(live), int(partial))
        receipt = Receipt()
        rc = lib.workspace_publish_sealed_worktree(C.byref(request), C.byref(limits), C.byref(receipt))
        return rc, C.get_errno(), receipt, live
    finally:
        for fd in fds:
            os.close(fd)


with tempfile.TemporaryDirectory(prefix="workspace-publish-partial-") as temporary:
    root = Path(temporary)
    rc, error, receipt, live = case(root / "merge", True, False)
    assert rc == 0 and receipt.state == 2 and receipt.applied == 2, (rc, error, receipt.applied, receipt.state)
    assert (live / "input.txt").read_text() == "after"
    assert (live / ".tmp/new.txt").read_text() == "new"
    assert (live / ".tmp/old.txt").read_text() == "old"
    print("PASS partial baseline merged new file into existing live .tmp directory", flush=True)

    rc, error, receipt, live = case(root / "strict", False, False)
    assert rc == -1 and error == errno.ESTALE, (rc, error)
    assert (live / "input.txt").read_text() == "before" and not (live / ".tmp/new.txt").exists()
    print("PASS full baseline still rejects a directory absent from its snapshot", flush=True)

    rc, error, receipt, live = case(root / "overwrite", True, True)
    assert rc == 0 and receipt.state == 2 and receipt.applied == 2, (rc, error, receipt.applied, receipt.state)
    assert (live / ".tmp/old.txt").read_text() == "overwrite"
    print("PASS partial baseline allows overwriting only existing .tmp scratch file", flush=True)
