"""仅使用独立私有目录和真实 Unix 端口，不加载模型、用户设置和凭据。"""
import argparse
import concurrent.futures
from contextlib import closing, contextmanager
import ctypes as c
import hashlib
import json
import os
from pathlib import Path
import resource
import signal
import socket
import stat
import subprocess
import sys
import tempfile
import threading
import time

from repro import Options


def enc(value):
    return json.dumps(value, ensure_ascii=False, separators=(',', ':')).encode()


release = c.CDLL(None).free
release.argtypes, release.restype = [c.c_void_p], None
catalog = enc(dict(providers=[dict(id='p', name='P', routeID='route')],
                   models=[dict(id='m', name='M', providerID='p', model='wire')], projects=[]))
space = 'q21-journal-{}'.format(os.getpid())


class Library:
    def __init__(self, path):
        self.path = Path(path).resolve()
        self.library = c.CDLL(str(self.path))
        p, s, i = c.c_void_p, c.c_char_p, c.c_int
        for name, args, result in (
            ('open_with_options', [s, c.POINTER(Options)], p), ('catalog', [p, s, i], i),
            ('close', [p], None), ('take', [p], p), ('drain', [p], None),
            ('bind', [p, s, s, s, s], i), ('progress', [p, s, s], i),
            ('finish', [p, s, s, s, c.c_size_t, i], i),
            ('finish_with_diagnostic', [p, s, s, s, c.c_size_t, i, s], i),
            ('review_begin', [p, s, s, s, c.c_uint], i), ('review_poll', [p, s, i], i)
        ):
            func = getattr(self.library, 'dc_native_service_' + name, None)
            if func is not None:
                func.argtypes, func.restype = args, result
                setattr(self, name, func)

    def open(self, root, mcp=False):
        opts = Options(b'Jobs', space.encode(), int(mcp), 1)
        return self.open_with_options(os.fsencode(root), c.byref(opts))

    def reject(self, root):
        h = self.open(root)
        if h:
            self.close(h)
            raise AssertionError('损坏记录或并发写者未被拒绝')

    @contextmanager
    def owner(self, root, mcp=False):
        h = self.open(root, mcp)
        assert h, str(self.path)
        try:
            assert self.catalog(h, catalog, 1)
            assert (root / 'mcp-server.json').exists() == mcp
            info = json.loads((root / 'command-server.json').read_text())
            assert info['protocol'] == 'dunlin.command.local.v1'
            with closing(Session(info['socket'], self, h)) as client:
                yield client
        finally:
            self.close(h)
        assert not (root / 'command-server.json').exists()


class Session:
    def __init__(self, address, lib, handle):
        self.lib, self.h, self.address = lib, handle, address
        self.peer = socket.socket(socket.AF_UNIX)
        self.peer.settimeout(10)
        self.peer.connect(address)
        self.channel = self.peer.makefile('rwb')
        self.seq = 0

    def close(self):
        self.channel.close()
        self.peer.close()

    def rpc(self, method, params):
        self.seq += 1
        self.channel.write(enc(dict(jsonrpc='2.0', id=self.seq, method=method, params=params)) + b'\n')
        self.channel.flush()
        line = self.channel.readline(1048577)
        assert line.endswith(b'\n') and len(line) <= 1048576
        assert b'PRIVATE-MARK' not in line and b'fingerprint' not in line
        reply = json.loads(line)
        assert reply['id'] == self.seq
        return reply

    def cmd(self, method, error=None, **args):
        reply = self.rpc('dunlin/command/' + method, args)
        assert 'result' in reply, reply
        result = reply['result']
        assert result['ok'] is (error is None), (method, result)
        if error:
            assert result['data'] == dict(error=error), result
        return result['data']

    def init_mcp(self):
        assert 'result' in self.rpc('initialize', dict(protocolVersion='2025-11-25',
                                    capabilities={}, clientInfo=dict(name='journal', version='1')))
        self.channel.write(b'{"jsonrpc":"2.0","method":"notifications/initialized"}\n')
        self.channel.flush()
        assert len(self.rpc('tools/list', {})['result']['tools']) == 6

    def mcp(self, name, error=None, **args):
        result = self.rpc('tools/call', dict(name='dunlin_' + name, arguments=args))['result']
        assert result['isError'] is bool(error), result
        data = json.loads(result['content'][0]['text'])
        if error:
            assert data == dict(error=error)
        return data

    def follow(self, req, error=None, **overrides):
        args = dict(chat_id='chat', prompt='PRIVATE-MARK', request_id=req, tools='none')
        args.update(overrides)
        return self.cmd('followup', error, **args)

    def start(self, req, error=None):
        return self.cmd('start', error, provider='p', model='m', prompt='PRIVATE-MARK', request_id=req, tools='none')

    def take(self, task, op='followup'):
        ptr = self.lib.take(self.h)
        assert ptr
        try:
            value = json.loads(c.string_at(ptr))
        finally:
            release(ptr)
        assert value['operation'] == op and value['id'] == task
        assert self.lib.bind(self.h, task.encode(), b'chat', b'm', b'')
        assert not self.lib.take(self.h)
        return value

    def finish(self, task, state='completed', text='done', facts=None):
        raw = text.encode()
        args = self.h, task.encode(), state.encode(), raw, len(raw), 0
        if facts is None:
            assert self.lib.finish(*args)
        else:
            assert self.lib.finish_with_diagnostic(*args, enc(facts))

    def complete(self, req, state='completed'):
        key = self.follow(req)['id']
        self.take(key)
        self.finish(key, state)
        return key

    def find(self, key):
        return self.cmd('request', request_id=key)

    def resume(self, task, key, error=None):
        return self.cmd('continue', error, task_id=task, request_id=key)


def fingerprint(directory):
    return {p.name: hashlib.sha256(p.read_bytes()).hexdigest() for p in directory.glob('*.json')}


def compatibility(cur, root, old):
    jobs = root / 'Jobs'
    with old.owner(root) as s:
        first = s.start('legacy-start')['id']
        s.take(first, 'start')
        s.finish(first, 'waiting_budget')
        s.resume(first, 'legacy-resume')
        s.take(first, 'continue')
        s.finish(first)
        budget = s.complete('legacy-paused', 'waiting_budget')
    original = fingerprint(jobs)
    with cur.owner(root) as s:
        assert s.find('legacy-resume')['id'] == first == s.start('legacy-start')['id']
        assert s.resume(first, 'legacy-resume')['state'] == 'completed'
        assert s.find('legacy-paused')['state'] == 'waiting_budget'
        assert fingerprint(jobs) == original and not s.lib.take(s.h)
        s.resume(budget, 'upgraded-resume')
        s.take(budget, 'continue')
        s.finish(budget)
        another = s.complete('current-paused', 'waiting_budget')
    with old.owner(root) as s:
        assert s.resume(budget, 'upgraded-resume')['id'] == budget
        assert s.follow('current-paused')['id'] == another and not s.lib.take(s.h)
        s.resume(another, 'rollback-resume')
        s.take(another, 'continue')
        s.finish(another)
        for i in range(125):
            s.complete('old-{}'.format(i))
        s.follow('overflow', 'native_task_retention_limit')
    before = fingerprint(jobs)
    assert len(before) == 128
    with cur.owner(root) as s:
        assert s.find('rollback-resume')['id'] == another
        for i in range(125):
            assert s.find('old-{}'.format(i))['state'] == 'completed'
        assert fingerprint(jobs) == before and not s.lib.take(s.h)
        s.complete('overflow')
        s.complete('turn-130')
    after = fingerprint(jobs)
    assert len(after) == 130 and before.items() <= after.items()
    old.reject(root)
    assert after == fingerprint(jobs)
    with cur.owner(root) as s:
        assert s.find('rollback-resume')['id'] == another
        assert s.find('legacy-resume')['id'] == first
        assert s.follow('turn-130')['state'] == 'completed'
        assert not s.lib.take(s.h)
    print('PASS upgrade, old owner continuation, 128 -> 130, fail-closed downgrade, no record loss', old.path.name)


def protected(cur, root):
    jobs = root / 'Jobs'
    with cur.owner(root) as s:
        s.complete('cold')
        unknown = s.complete('uncertain', 'unknown')
        cancelled = s.complete('stop', 'cancelled')
        active = s.follow('lost')['id']
        s.take(active)
        assert s.lib.progress(s.h, active.encode(), b'waiting_approval')
    with cur.owner(root) as s:
        assert s.find('lost')['state'] == 'interrupted'
        waiting = [s.complete('hold-{}'.format(n), 'waiting_budget') for n in range(125)]
        s.follow('filled', 'native_task_retention_limit')
        assert s.find('cold')['state'] == 'completed'
        assert not s.lib.take(s.h)
    fixed = fingerprint(jobs)
    with cur.owner(root) as s:
        for key, task, state in [('lost', active, 'interrupted'), ('stop', cancelled, 'cancelled'),
                                 ('uncertain', unknown, 'unknown')]:
            row = s.find(key)
            assert row['id'] == task and row['state'] == state and row['native_recovery_required']
            s.resume(task, 'blocked-' + key, 'native_review_required_or_not_budget_paused')
        for n, task in enumerate(waiting):
            assert s.find('hold-{}'.format(n))['id'] == task
            assert s.cmd('status', task_id=task)['state'] == 'waiting_budget'
        assert fingerprint(jobs) == fixed
        s.follow('filled', 'native_task_retention_limit')
        s.resume(waiting[0], 'manual')
        s.follow('concurrent', 'native_task_already_active')
        s.take(waiting[0], 'continue')
        s.finish(waiting[0])
        s.complete('filled')
        s.cmd('cancel', task_id=waiting[1])
        assert s.find('hold-1')['native_recovery_required']
    with cur.owner(root) as s:
        assert s.resume(waiting[0], 'manual')['state'] == 'completed'
        assert s.find('hold-1')['state'] == 'cancelled'
        assert s.find('uncertain')['native_recovery_required'] and not s.lib.take(s.h)
    print('PASS 128 protected slots: 125 budget, interrupted, unknown, dispatched-cancelled; explicit resume frees one')


def boundary(cur, root):
    jobs = root / 'Jobs'
    with cur.owner(root, True) as s:
        s.init_mcp()
        mcp_task = None
        for i in range(128):
            item = s.mcp('start_task', request_id='mcp-{}'.format(i), prompt='m')
            mcp_task = mcp_task or item['id']
            assert s.mcp('cancel_task', task_id=item['id'])['state'] == 'cancelled'
        s.mcp('start_task', 'native_task_retention_limit', request_id='mcp-new', prompt='m')
        assert s.mcp('status')['retained_tasks'] == 128
        s.cmd('request', 'native_request_not_found', request_id='mcp-0')
        s.follow('mcp-0', 'request_id_conflict')
        token = 'q' + '1' * 64
        args = dict(prompt='[queued]', delivery=token, tools='ask', approval='saved')
        task = s.follow('delivery', **args)['id']
        work = s.take(task)
        assert work['delivery'] == token and work['approval'] == 'saved'
        for n in range(64):
            s.finish(task, 'waiting_budget')
            s.resume(task, 'resume-{}'.format(n))
            work = s.take(task, 'continue')
            assert 'delivery' not in work
        s.finish(task, 'waiting_budget')
        s.resume(task, 'resume-extra', 'native_continuation_limit')
        s.finish(task, 'failed', facts=dict(status='denied', transportObserved=True, approvalObserved=True))
        for i in range(130):
            s.complete('mix-{}'.format(i))
        assert s.find('delivery')['diagnostic']['status'] == 'denied'
        assert s.mcp('status')['retained_tasks'] == 128
    history = fingerprint(jobs)
    assert len(history) == 259
    with cur.owner(root, True) as s:
        s.init_mcp()
        assert s.mcp('start_task', request_id='mcp-0', prompt='m')['id'] == mcp_task
        s.mcp('start_task', 'native_task_retention_limit', request_id='mcp-new', prompt='m')
        s.mcp('start_task', 'request_id_conflict', request_id='resume-8', prompt='m')
        s.mcp('start_task', 'arguments_do_not_match_advertised_schema', request_id='mcp-wrong', prompt='t', approval='saved')
        assert 'diagnostic' not in s.mcp('task_status', task_id=task)
        assert s.find('delivery')['diagnostic']['status'] == 'denied'
        assert s.follow('delivery', **args)['id'] == task
        s.follow('delivery', 'request_id_conflict', **dict(args, delivery='q' + '2'*64))
        assert s.cmd('cancel', task_id=task)['state'] == 'failed'
        for i in range(64):
            key = 'resume-{}'.format(i)
            assert s.find(key)['id'] == task
            assert s.resume(task, key)['state'] == 'failed'
            s.follow(key, 'request_id_conflict')
            s.resume(mcp_task, key, 'request_id_conflict')
        assert not s.lib.take(s.h) and fingerprint(jobs) == history
        assert b'PRIVATE-MARK' not in (jobs/'requests.v1').read_bytes()
    print('PASS 128 MCP + 131 Command, all 64 continuation IDs, delivery consumed once, private diagnostics, quota and conflicts')


def concurrency(cur, root):
    with cur.owner(root) as s:
        cur.reject(root)
        for i in range(160):
            s.complete('once-{}'.format(i))
        group = threading.Barrier(3)

        def worker(index):
            with closing(Session(s.address, cur, s.h)) as peer:
                group.wait(timeout=5)
                task = peer.follow('race')['id']
                for n in range(60):
                    req = 'once-{}'.format((index * 60 + n) % 160)
                    assert peer.follow(req)['id'] == peer.find(req)['id']
                    peer.follow(req, 'request_id_conflict', prompt='changed')
                return task

        with concurrent.futures.ThreadPoolExecutor(max_workers=3) as pool:
            ids = list(pool.map(worker, range(3)))
        assert len(set(ids)) == 1
        s.take(ids[0])
        assert s.follow('race')['state'] == 'running'
        s.follow('other', 'native_task_already_active')
        s.finish(ids[0])
        assert not s.lib.take(s.h)
    assert len(fingerprint(root / 'Jobs')) == 161
    print('PASS competing writer denied; three simultaneous peers, same-ID race accepted once, concurrent cold lookup')


def damaged(cur, root):
    jobs = root / 'Jobs'
    with cur.owner(root) as s:
        a = s.complete('a', 'waiting_budget')
        s.resume(a, 'continue-a')
        s.take(a, 'continue')
        s.finish(a)
        b = s.complete('b')
    pa, pb, idx = jobs/(a+'.json'), jobs/(b+'.json'), jobs/'requests.v1'
    assert stat.S_IMODE(idx.stat().st_mode) == 0o600
    original, other, index = pa.read_bytes(), pb.read_bytes(), idx.read_bytes()
    for raw in [b'{', b'[]', b'x'*2097153, enc(dict(json.loads(original), text='corrupt')),
                enc(dict(json.loads(original), request_id='renamed')),
                enc(dict(json.loads(original), continuations=[])),
                enc(dict(json.loads(original), continuations=['b'])),
                enc(dict(json.loads(original), state='waiting_budget'))]:
        pa.write_bytes(raw)
        cur.reject(root)
        assert pa.read_bytes() == raw and pb.read_bytes() == other and idx.read_bytes() == index
    pa.write_bytes(original)
    saved = root/'saved'
    pa.rename(saved)
    cur.reject(root)
    pa.symlink_to(saved)
    cur.reject(root)
    pa.unlink()
    os.link(saved, pa)
    cur.reject(root)
    pa.unlink()
    os.mkfifo(str(pa), 0o600)
    cur.reject(root)
    pa.unlink()
    saved.rename(pa)
    pa.chmod(0o644)
    cur.reject(root)
    pa.chmod(0o600)
    idx.chmod(0o644)
    cur.reject(root)
    idx.chmod(0o600)
    idx.write_bytes(bytes([index[0] ^ 1])+index[1:])
    cur.reject(root)
    idx.write_bytes(index[:-7])
    partial = jobs/('.mcp-write-'+'a'*32)
    partial.write_bytes(b'partial')
    partial.chmod(0o600)
    with cur.owner(root) as s:
        assert s.find('continue-a')['id'] == a and not s.lib.take(s.h)
        assert not partial.exists() and idx.stat().st_size == len(index)
    idx.rename(root/'index-save')
    with cur.owner(root) as s:
        assert s.find('a')['id'] == a and s.find('continue-a')['id'] == a
        assert not s.lib.take(s.h)
        pa.rename(saved)
        s.follow('a', 'native_storage_unavailable')
        s.follow('new', 'native_storage_unavailable')
        assert not s.lib.take(s.h)
    saved.rename(pa)
    with cur.owner(root) as s:
        assert s.find('a')['id'] == a
        idx.write_bytes(b'')
        s.follow('a', 'native_storage_unavailable')
        s.follow('new', 'native_storage_unavailable')
        assert not s.lib.take(s.h)
    with cur.owner(root) as s:
        assert s.find('continue-a')['id'] == a and not s.lib.take(s.h)
    assert pa.read_bytes() == original and pb.read_bytes() == other
    print('PASS malformed/oversized, duplicate and missing IDs, missing/modified result, links, FIFO, private modes, torn index replay fence')


def swapped(cur, root):
    # 交换两条各自校验正确的行。即便文件长度不变，也不能把已有请求视作新号。
    with cur.owner(root) as s:
        first = s.complete('stable')
        s.complete('other')
        path = root / 'Jobs' / 'requests.v1'
        raw = path.read_bytes()
        assert len(raw) % 4 == 0
        width = len(raw) // 4
        path.write_bytes(raw[2*width:3*width] + raw[width:])
        result = s.rpc('dunlin/command/followup', dict(chat_id='chat', prompt='PRIVATE-MARK',
                                                        request_id='stable', tools='none'))['result']
        assert result == dict(ok=False, data=dict(error='native_storage_unavailable')), (first, result)
        assert not s.lib.take(s.h)
    print('PASS same-size displaced index row could not free a known ID')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('library')
    parser.add_argument('temporary')
    parser.add_argument('--old', action='append', default=[])
    parser.add_argument('--only')
    args = parser.parse_args()
    lib = Library(args.library)
    base = Path(args.temporary).resolve()
    for case, params in ([(compatibility, [Library(p)]) for p in args.old] +
                         [(fn, []) for fn in (protected, boundary, concurrency, damaged, swapped)]):
        if args.only and args.only != case.__name__:
            continue
        with tempfile.TemporaryDirectory(dir=str(base)) as folder:
            print('RUN', case.__name__, flush=True)
            case(lib, Path(folder), *params)


if __name__ == '__main__':
    main()
