"""仅操作本次启动的隔离 Dunlin 窗口，记录由操作者逐项选择的动作和结果。"""
from contextlib import contextmanager
import os
from pathlib import Path
import re
import shlex
import subprocess
import sys
import time


@contextmanager
def window(app, ax, root, output, data=None):
    build = (Path(__file__).resolve().parents[1] / 'build').resolve(strict=True)
    root = Path(root).resolve(strict=True)
    data = (root / 'state' if data is None else Path(data)).resolve(strict=True)
    assert sys.platform == 'darwin' and build in root.parents and root in data.parents
    assert Path(app).resolve(strict=True).name == 'Dunlin Copilot'
    assert Path(ax).is_file() and __debug__
    output = Path(output)
    output.mkdir(mode=0o700, parents=True, exist_ok=False)
    home = root / 'window-home'
    home.mkdir(mode=0o700, exist_ok=True)
    assert not home.is_symlink()
    env = dict(os.environ, HOME=str(home), CFFIXED_USER_HOME=str(home), TMPDIR=str(home),
               NO_PROXY='127.0.0.1,localhost', no_proxy='127.0.0.1,localhost',
               XDG_CONFIG_HOME=str(home), XDG_CACHE_HOME=str(home), XDG_DATA_HOME=str(home))
    for key in ('HTTP_PROXY', 'HTTPS_PROXY', 'ALL_PROXY'):
        env[key] = env[key.lower()] = 'http://127.0.0.1:1'
    with (root / ('app-' + output.name + '.log')).open('xb') as log, (output / 'window.log').open('x') as trace:
        proc = subprocess.Popen([app, '--data-dir', str(data)], env=env, stdout=log, stderr=log)

        def run(*args, required=True):
            if proc.poll() is not None:
                raise RuntimeError(('退出', proc.returncode))
            # AppKit 在工作表动画中会短暂返回空窗口列表。只有目标尚未定位时可重查，
            # 只要 AX 已发送按钮动作就禁止重发，超时或其他失败原样报告。
            for attempt in range(12):
                response = subprocess.run([ax, str(proc.pid), *args], text=True, capture_output=True, timeout=18,
                                          env=dict(os.environ, DUNLIN_AX_WINDOWS='1'))
                # 不完整的窗口快照不能用于否定断言，即使调用方允许临时找不到控件。
                if response.returncode == 5 and '验收窗口超过节点上限' in response.stderr:
                    print(time.time_ns(), 'truncated', response.stderr.strip(), file=trace, flush=True)
                    raise RuntimeError(response.stderr.strip())
                if response.returncode != 2 or not response.stdout.startswith('not found '):
                    break
                print(time.time_ns(), 'missing', shlex.join(args), attempt, file=trace, flush=True)
                time.sleep(.16)
            print(time.time_ns(), shlex.join(args), response.returncode, response.stdout.rstrip(), file=trace, flush=True)
            if required and response.returncode:
                raise RuntimeError((args, response.returncode, response.stdout))
            return response.stdout.strip()

        def matches(view, marker):
            # 历史会话的标识符可能包含 chat.stop，必须核对真实按钮的角色和完整标识符。
            if marker == 'chat.stop':
                return re.search(r'(?m)^\d+ AXButton chat\.stop(?: |$)', view) is not None
            return marker in view

        def expect(*markers, absent=(), limit=30):
            deadline = time.monotonic() + limit
            while time.monotonic() < deadline:
                view = run('dump', required=False)
                if view and all(matches(view, item) for item in markers) and not any(matches(view, item) for item in absent):
                    return view
                time.sleep(.18)
            raise AssertionError((markers, absent, view[:800]))

        try:
            deadline = time.monotonic() + 15
            while time.monotonic() < deadline:
                assert proc.poll() is None
                p = subprocess.run(['/usr/bin/lsappinfo', 'info', '-only', 'bundleID', '-app', str(proc.pid)],
                                   capture_output=True, text=True)
                if 'org.dunlin.desktop' in p.stdout:
                    break
                time.sleep(.12)
            else:
                raise AssertionError('隔离窗口未注册')
            print('Copilot', proc.pid, data, file=trace, flush=True)
            expect('AXWindow')
            yield run, expect, proc
        finally:
            if proc.poll() is None:
                try:
                    run('quit')
                    try:
                        proc.wait(timeout=6)
                    except subprocess.TimeoutExpired:
                        run('dump', required=False)
                        proc.wait(timeout=32)
                except Exception:
                    if proc.poll() is None:
                        proc.terminate()
                        proc.wait(timeout=15)
                    raise
            print('Exit', proc.returncode, file=trace, flush=True)


if __name__ == '__main__':
    if not __debug__ or len(sys.argv) != 5:
        raise SystemExit('需要应用二进制、AX 路径、隔离根和新证据目录')
    os.umask(0o077)
    with window(*sys.argv[1:]) as (run, expect, process):
        print('Ready', process.pid, flush=True)
        for line in sys.stdin:
            args = shlex.split(line)
            if not args:
                continue
            if args[0] == 'end':
                break
            if args[0] == 'dump':
                for row in run('dump').splitlines():
                    if len(args) == 1 or re.search(args[1], row, re.IGNORECASE):
                        print(row)
            elif args[0] in ('press', 'set', 'select', 'close', 'front', 'frame', 'nonempty', 'focus'):
                print(run(*args, required=False))
            print('ok', flush=True)
