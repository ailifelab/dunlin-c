"""测量固定 1200 ms 预算下真实 Guest 的启动与回收，不改调用栈或超时。"""
import ctypes as C
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time

assert sys.platform == 'darwin' and __debug__
lib = C.CDLL(sys.argv[1])
P, S = C.c_void_p, C.c_char_p
Check = C.CFUNCTYPE(C.c_int, P)


class Hooks(C.Structure):
    _fields_ = [('user', P), ('event', P), ('approve', P), ('cancelled', Check)]


start = lib.dc_worker_guest_open_script_macos
start.argtypes, start.restype = [S, C.c_int, C.c_uint, C.POINTER(Hooks), C.POINTER(S)], P
lib.dc_worker_close.argtypes, lib.dc_worker_close.restype = [P], None
lib.dc_free.argtypes, lib.dc_free.restype = [P], None


def helpers():
    p = subprocess.run(['pgrep', '-P', str(os.getpid()), '-x', 'dunlin-worker-guest-helper'],
                       stdout=subprocess.PIPE, text=True)
    assert p.returncode in (0, 1)
    return p.stdout.split()


points = []


@Check
def mark(_):
    # worker_guest_macos.c 第一次检测取消在准备资源之前，第二次在资源准备完毕后。
    if len(points) < 2:
        points.append(time.monotonic_ns())
    return 0


hooks = Hooks(None, None, None, mark)
def cold_start():
    assert not helpers()
    points.clear()
    with tempfile.TemporaryDirectory(dir=os.environ['TMPDIR']) as tmp:
        error = S()
        before = time.monotonic_ns()
        worker = start(os.fsencode(tmp), 0, 1200, C.byref(hooks), C.byref(error))
        end = time.monotonic_ns()
        try:
            assert len(points) == 2, (points, error.value)
            assert bool(worker) != bool(error.value)
            if worker:
                assert len(helpers()) == 1
            else:
                assert error.value == b'timeout', error.value
        finally:
            failed = error.value.decode() if error.value else None
            if error:
                lib.dc_free(error)
            closed = time.monotonic_ns()
            if worker:
                lib.dc_worker_close(worker)
            finish = time.monotonic_ns()
        assert not helpers()
        print(json.dumps(dict(process=os.getpid(), cold=True, budget_ms=1200,
                              result='pass' if worker else 'fail', error=failed,
                              verify_stage_ms=round((points[1]-points[0])/1e6, 2),
                              helper_handshake_ms=round((end-points[1])/1e6, 2),
                              open_ms=round((end-before)/1e6, 2),
                              close_ms=round((finish-closed)/1e6, 2), live_after_close=0)), flush=True)
    assert not Path(tmp).exists()
    # 独立进程的第一笔就要满足原预算，不能拿热身后的结果或均值代替。
    assert worker and end-before <= 1200 * 1000000, (failed, (end-before) / 1e6)


if __name__ == '__main__':
    cold_start()
