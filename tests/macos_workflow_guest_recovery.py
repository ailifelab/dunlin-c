"""未打包 Python 宿主必须拒绝暂存，主库重启只清理匹配的私有工作目录。"""
import ctypes as C
import errno
import os
from pathlib import Path
import sys
import tempfile

from desktop_skill_draft_management import SDK

if not __debug__ or sys.platform != 'darwin':
    raise SystemExit('需要 macOS 且必须启用断言')

library = Path(sys.argv[1]).resolve()
sdk = SDK(library)
stage = C.CDLL(str(library), use_errno=True).dunlin_worker_guest_stage_from_self
stage.argtypes = [C.c_int, C.c_void_p]
stage.restype = C.c_int

with tempfile.TemporaryDirectory(dir=os.environ['TMPDIR']) as directory:
    base = Path(directory)
    task = base/'task'
    task.mkdir(mode=0o700)
    sentinel = task/'keep'
    sentinel.write_bytes(b'preserved')
    fd = os.open(task, os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW)
    try:
        # 按 worker_guest_bundle.h 的四个路径、CDHash 和摘要分配并预填，检查失败时全部清零。
        size = os.fpathconf(fd, 'PC_PATH_MAX') * 4 + 20 + 65
        files = C.create_string_buffer(b'x' * size, size)
        result = stage(fd, files)
        error = C.get_errno()
        print('stage_from_self', result, errno.errorcode.get(error, error), flush=True)
        assert result == -1 and error in (errno.ENOTDIR, errno.ENOENT, errno.EACCES)
        assert files.raw == bytes(size)
        assert list(task.iterdir()) == [sentinel] and sentinel.read_bytes() == b'preserved'
    finally:
        os.close(fd)

    state = base/'state'
    state.mkdir(mode=0o700)
    db = sdk.lib.dc_open(os.fsencode(state))
    assert db
    sdk.lib.dc_close(db)
    root = state/'Compatibility'/'dsh'
    root.mkdir(parents=True, mode=0o700, exist_ok=True)
    stale = root/'workflow.Abcd1234'
    stale.mkdir()
    (stale/'payload').write_text('stale')
    (stale/'link').symlink_to(task)
    link = root/'workflow.Link1234'
    link.symlink_to(task)
    keep = root/'workflow.Abcd12345'
    keep.mkdir()
    regular = root/'workflow.File1234'
    regular.write_text('keep')
    for attempt in (1, 2):
        db = sdk.lib.dc_open(os.fsencode(state))
        assert db
        sdk.lib.dc_close(db)
        assert not os.path.lexists(stale)
        assert link.is_symlink() and link.resolve() == task
        assert keep.is_dir() and regular.read_text() == 'keep'
        assert sentinel.read_bytes() == b'preserved'
        print('PASS reopen=%d stale removed, links, unrelated directory and file protected' % attempt)
