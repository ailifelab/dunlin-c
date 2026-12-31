"""用独立目录、真实本机协议与宿主回调复现第 129 个请求被拒。"""
import ctypes as c
import json
import os
from pathlib import Path
import socket
import sys
import tempfile


class Options(c.Structure):
    _fields_ = [('journal', c.c_char_p), ('runtime', c.c_char_p),
                ('mcp', c.c_int), ('command', c.c_int)]


def exercise(library, root):
    lib = c.CDLL(str(library.resolve()))
    p, s, i = c.c_void_p, c.c_char_p, c.c_int
    for method, args, ret in (
        ('open_with_options', [s, c.POINTER(Options)], p),
        ('catalog', [p, s, i], i), ('take', [p], p),
        ('bind', [p, s, s, s, s], i), ('close', [p], None),
        ('finish', [p, s, s, s, c.c_size_t, i], i)
    ):
        func = getattr(lib, 'dc_native_service_' + method)
        func.argtypes, func.restype = args, ret
    release = c.CDLL(None).free
    release.argtypes, release.restype = [p], None
    opts = Options(b'Jobs', ('q21-jr-' + str(os.getpid())).encode(), 0, 1)
    catalog = b'{"providers":[{"id":"p","name":"P"}],"models":[{"id":"m","providerID":"p","name":"M"}],"projects":[]}'
    for first, last in [(1, 128), (129, 130)]:
        handle = lib.dc_native_service_open_with_options(os.fsencode(root), c.byref(opts))
        assert handle and lib.dc_native_service_catalog(handle, catalog, 1)
        try:
            addr = json.loads((root / 'command-server.json').read_text())['socket']
            with socket.socket(socket.AF_UNIX) as conn, conn.makefile('rwb') as stream:
                conn.settimeout(5)
                conn.connect(addr)
                for n in range(first, last + 1):
                    args = dict(request_id='turn-' + str(n), tools='none', prompt='hello')
                    if n == 1:
                        args.update(provider='p', model='m')
                        op = 'start'
                    else:
                        args['chat_id'] = 'chat'
                        op = 'followup'
                    msg = dict(jsonrpc='2.0', id=n, method='dunlin/command/' + op, params=args)
                    stream.write(json.dumps(msg).encode() + b'\n')
                    stream.flush()
                    result = json.loads(stream.readline())['result']
                    if n in (1, 128, 129, 130):
                        print('request', n, result, flush=True)
                    assert result['ok'] and result['data']['state'] == 'queued', (n, result)
                    work = lib.dc_native_service_take(handle)
                    assert work
                    task = json.loads(c.string_at(work))
                    release(work)
                    assert task['id'] == result['data']['id'] and task['operation'] == op
                    key = task['id'].encode()
                    assert lib.dc_native_service_bind(handle, key, b'chat', b'm', b'')
                    assert lib.dc_native_service_finish(handle, key, b'completed', b'done', 4, 0)
                    assert not lib.dc_native_service_take(handle)
        finally:
            lib.dc_native_service_close(handle)
            print('v1 records after close', len(list((root / 'Jobs').glob('task_*.json'))), flush=True)
    print('PASS 130 real Command tasks with reopen at 128')


if __name__ == '__main__':
    with tempfile.TemporaryDirectory(dir=sys.argv[2]) as folder:
        exercise(Path(sys.argv[1]), Path(folder).resolve())
