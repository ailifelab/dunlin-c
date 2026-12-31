"""空闲目录探针只返回当前写入端的配置版本，失效的更改不会推进版本。"""
import ctypes as C
import json
import os
from pathlib import Path
import statistics
import sys
import tempfile
import time


lib = C.CDLL(sys.argv[1])
P, S = C.c_void_p, C.c_char_p
for name, args, result in (
    ('dc_open', [S], P), ('dc_close', [P], None), ('dc_free', [P], None),
    ('dc_workspace_request', [P, S], P), ('dc_read_view', [S, S], P),
):
    fn = getattr(lib, name)
    fn.argtypes, fn.restype = args, result


def read(ptr):
    assert ptr
    try:
        return json.loads(C.string_at(ptr))
    finally:
        lib.dc_free(ptr)


def request(op, ok=True, **args):
    data = json.dumps(dict(op=op, **args), ensure_ascii=False).encode()
    result = read(lib.dc_workspace_request(store, data))
    assert result['ok'] is ok, (op, result.get('error'))
    return result['data'] if ok else result['error']


def verify(version):
    revision = request('config.revision')
    assert revision == {'revision': version} and type(revision['revision']) is int
    cfg = request('config.list')
    assert cfg['revision'] == version
    return cfg


with tempfile.TemporaryDirectory(prefix='dunlin-revision-') as folder:
    for identity in ('first', 'second', 'first'):
        root = Path(folder) / identity
        initial = not root.exists()
        root.mkdir(mode=0o700, exist_ok=True)
        store = lib.dc_open(os.fsencode(root))
        assert store
        try:
            if not initial:
                old = verify(2)
                assert old['models'][-1]['name'] == '最后一项'
                assert request('config.save', revision=2, models=[], providers=[])['revision'] == 3
                assert not verify(3)['models']
                continue
            assert not verify(0)['models']
            assert request('config.revision', ok=False, id='x') == 'configuration_operation_unknown'
            assert not read(lib.dc_read_view(os.fsencode(root), b'{"op":"config.revision"}'))['ok']
            if identity == 'second':
                continue
            for version, size in enumerate((3, 1000), 1):
                models = [dict(id='m%d' % i, name='配置%d' % i, model='wire%d' % i,
                               endpoint='http://127.0.0.1:9/v1', protocolName='chat',
                               maxOutput=256, systemPrompt='独立私有提示' + 'X' * 128)
                          for i in range(size)]
                models[-1]['name'] = '最后一项'
                saved = request('config.save', revision=version - 1, models=models, providers=[])
                assert len(saved['models']) == size and saved == verify(version)
                assert request('config.save', ok=False, revision=version - 1,
                               models=[], providers=[]) == 'configuration_revision_conflict'
                request('config.save', ok=False, revision=version, models=[dict(models[0], maxOutput=-1)], providers=[])
                assert verify(version) == saved
                # 性能随本机负载变化，记录原值。全量调用次数由原生目录测试单独断言。
                for op, repeats in (('config.revision', 101), ('config.list', 7)):
                    samples = []
                    for _ in range(repeats):
                        start = time.monotonic()
                        response = request(op)
                        samples.append((time.monotonic() - start) * 1000)
                        assert response == ({'revision': version} if op == 'config.revision' else saved)
                    print(size, op, 'calls', repeats, 'median_ms', round(statistics.median(samples), 4))
        finally:
            lib.dc_close(store)
print('PASS revision only, invalid changes, isolated identities, persistence, deletion and last model')
