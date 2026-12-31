"""在独立身份目录、回环 HTTP 和实际文件上检查多槽委派，不运行外部模型。"""
import ctypes as C
import http.server
import json
import os
from pathlib import Path
import sqlite3
import sys
import tempfile
import threading
import time
import unittest
from macos_pair_tools import lib, Hooks, Cancel, Event, Approve, Model, encode, take, digest, call

if sys.platform != 'darwin' or not __debug__:
    raise SystemExit('需要 macOS 且必须启用断言')
lib.dc_open_agent_worker.argtypes = [C.c_void_p]
lib.dc_open_agent_worker.restype = C.c_void_p
P, S = C.c_void_p, C.c_char_p
lib.dc_add_chat.argtypes, lib.dc_add_chat.restype = [P, S, S, S], C.c_int
lib.dc_run_message_with_vault.argtypes = [P, S, S, S, P, S, S, P, P]
lib.dc_run_message_with_vault.restype = P


class Group(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory(prefix='mac-group-')
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.work = self.root / 'work'
        self.work.mkdir()
        self.state = self.root / 'state'
        self.state.mkdir(mode=0o700)
        self.db = lib.dc_open(os.fsencode(self.state))
        assert self.db
        self.addCleanup(lambda: lib.dc_close(self.db) if self.db else None)

    def request(self, op, ok=True, db=None, **args):
        reply = take(lib.dc_workspace_request(db or self.db, encode(dict(op=op, **args))))
        self.assertEqual(reply['ok'], ok, (op, reply))
        return reply.get('data' if ok else 'error')

    def configure(self, capacity, total, seconds):
        limits = dict(concurrency=capacity, maxChildren=total, timeoutSeconds=seconds)
        self.assertEqual(self.request('agents.setLimits', **limits), limits)
        return limits

    def test_limits(self):
        self.assertEqual(self.request('agents.limits'), dict(concurrency=2, maxChildren=8, timeoutSeconds=300))
        for c, n, t in ((0, 2, 1), (9, 9, 1), (1, 9, 1), (3, 2, 1), (3, 4, 0),
                        (3, 4, 301), (True, 4, 10), (2, 3.0, 20), (2, 4, '60'), (2**40, 8, 30)):
            self.request('agents.setLimits', ok=False, concurrency=c, maxChildren=n, timeoutSeconds=t)
        limits = self.configure(4, 6, 120)
        self.request('agents.setLimits', ok=False, spoof=1, **limits)
        lib.dc_close(self.db)
        self.db = lib.dc_open(os.fsencode(self.state))
        self.assertTrue(self.db)
        self.assertEqual(self.request('agents.limits'), limits)
        self.configure(1, 1, 30)

    def test_four_files(self):
        self.exercise('separate')

    def test_four_competing(self):
        self.exercise('same')

    def test_failure_isolated(self):
        self.exercise('failed')

    def test_single_cancel(self):
        self.exercise('cancel')

    def test_group_denial(self):
        self.exercise('deny')

    def test_eight(self):
        self.exercise('separate', 8)

    def test_deadline(self):
        self.exercise('deadline', 2)

    def test_foreground_project(self):
        self.exercise('separate', 3, 'window')

    def test_command_project(self):
        self.exercise('same', 3, 'command')

    def exercise(self, case, count=4, foreground=None):
        tasks = [f'worker{i}' for i in range(count)]
        paths = ['common.txt' if case == 'same' else f'{t}.txt' for t in tasks]
        for path in set(paths):
            (self.work/path).write_text('start')
        limits = self.configure(count, count, 2 if case == 'deadline' else 60)
        server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Model)
        server.errors = []
        server_thread = threading.Thread(target=server.serve_forever, kwargs={'poll_interval': .02}, daemon=True)
        self.addCleanup(server.server_close)
        self.addCleanup(server_thread.join, 2)
        self.addCleanup(server.shutdown)
        control = lib.dc_open_agent_worker(self.db)
        assert control
        self.addCleanup(lib.dc_close, control)
        first = threading.Barrier(count, timeout=8)
        read = threading.Barrier(count, timeout=8)
        receipts, approvals, events, calls, edits = [], [], [], [], {}
        launched = threading.Event()
        release = threading.Event()
        self.addCleanup(release.set)
        cancel_errors = []

        def respond(request):
            ms = request['messages']
            task = next(m['content'] for m in reversed(ms) if m['role'] == 'user')
            last = ms[-1]
            tools = {x['function']['name']: x['function'] for x in request.get('tools', [])}
            if task == 'leader':
                if last['role'] == 'user':
                    if foreground:
                        self.assertFalse({'workflow', 'send_child_message', 'interrupt_agent'} & tools.keys())
                    schema = tools['delegate_parallel']['parameters']['properties']
                    self.assertEqual(schema['tasks']['maxItems'], count)
                    return call('group', 'delegate_parallel', tasks=tasks, tools='project')
                self.assertEqual(last['tool_call_id'], 'group')
                receipts.extend(json.loads(last['content']))
                return dict(role='assistant', content='aggregated')
            i = tasks.index(task)
            path = paths[i]
            self.assertFalse({'shell', 'delegate_agent', 'workflow', 'delegate_parallel'} & tools.keys())
            if last['role'] == 'user':
                calls.append(task)
                first.wait()
                if case in ('cancel', 'deadline'):
                    launched.set()
                    if case == 'deadline' or i == 0:
                        release.wait(6)
                    return dict(role='assistant', content=task)
                if case == 'failed' and i == 0:
                    # 非重试 HTTP 错误，剩余子任务仍需完成。
                    self.send_failure.set()
                    raise ConnectionRefusedError('fixture failure')
                if case == 'failed':
                    return dict(role='assistant', content=task)
                return call('read'+task, 'read_file', path=path)
            data = json.loads(last['content'])
            if last['tool_call_id'] == 'read'+task:
                self.assertEqual(data['sha256'], digest('start'))
                self.assertEqual(data['text'], 'start')
                read.wait()
                return call('edit'+task, 'write_file', path=path, expected_sha256=data['sha256'], text=task)
            self.assertEqual(last['tool_call_id'], 'edit'+task)
            self.assertNotIn(task, edits)
            edits[task] = data
            return dict(role='assistant', content=task)

        self.send_failure = threading.Event()
        server.respond = respond
        server_thread.start()
        model = dict(id='a', name='Fixture', endpoint=f'http://127.0.0.1:{server.server_port}/v1',
                     model='group-test', protocolName='chat', maxOutput=512, authentication='none')
        rev = self.request('config.save', revision=0, models=[model], providers=[])['revision']
        self.request('projects.create', id='p', name='p', path=str(self.work), instructions='',
                     model='a', policy='ask', context=[])
        cfg = self.request('config.model', id='a', revision=rev)
        cfg.update(stream=False, desktop_tools='ask')
        if foreground:
            self.assertTrue(lib.dc_add_chat(self.db, b'chat1', b'Source', os.fsencode(self.work)))
            self.request('chats.update', id='chat1', field='model', value='a')
            self.request('chats.update', id='chat1', field='project', value='p')
            if foreground == 'command':
                cfg.update(desktop_command_input=True, desktop_native_round_budget=True)
        else:
            self.request('agents.create', id='leader', project='p', model='a', task='leader',
                         revision=rev, chat='', parent='')

        @Event
        def event(_, key, raw):
            if key.startswith(b'agent.children') or key == b'agent.approval':
                events.append((key.decode(), json.loads(raw), threading.get_ident()))

        @Approve
        def approve(_, key, raw):
            # 只匹配本测试预定义的固定输入，没有通用允许分支。
            data = json.loads(raw)
            approvals.append((key.decode(), data, threading.get_ident()))
            if key == b'delegate_agent':
                idx = len(approvals)-1
                return int(idx < count and data == dict(task=tasks[idx], tools='project')
                           and not (case == 'deny' and idx == 2))
            if key != b'write_file' or data.get('text') not in tasks or case not in ('separate', 'same'):
                return 0
            idx = tasks.index(data['text'])
            return int(data == dict(path=paths[idx], expected_sha256=digest('start'), text=tasks[idx]))

        def interrupt():
            try:
                assert launched.wait(8)
                jobs = self.request('agents.list', db=control)
                job = next(j for j in jobs if j['task'] == tasks[0])
                self.assertEqual(job['state'], 'running')
                self.request('agents.setLimits', db=control, ok=False, **limits)
                self.request('agents.cancel', db=control, id=job['id'])
                time.sleep(.4)
            except BaseException as exc:
                cancel_errors.append(exc)
            finally:
                release.set()

        if case == 'cancel':
            thread = threading.Thread(target=interrupt)
            thread.start()
            self.addCleanup(thread.join, 10)
        hooks = Hooks(None, event, approve, Cancel(lambda _: 0))
        start = time.monotonic()
        if foreground:
            vault = (P*3)()
            result = take(lib.dc_run_message_with_vault(self.db, b'chat1', encode(cfg), b'leader',
                          C.byref(hooks), b'', None, None, vault if foreground == 'window' else None))
        else:
            result = take(lib.dc_agent_execute(self.db, b'leader', encode(cfg), b'', C.byref(hooks)))
        elapsed = time.monotonic() - start
        release.set()
        if case == 'cancel':
            thread.join(10)
        if cancel_errors:
            raise cancel_errors[0]
        if case == 'failed':
            self.assertTrue(self.send_failure.is_set())
            self.assertEqual([type(e) for e in server.errors], [ConnectionRefusedError])
        elif server.errors:
            raise server.errors[0]
        # C 协调器在自己的异步执行线程调用宿主。以实际父任务审批线程为准，
        # 确认每个子任务的审批和状态都回到同一个线程，不能误用 Python 入口线程。
        owners = {tid for k, data, tid in events if k == 'agent.approval' and data['job'] == 'leader'}
        if foreground:
            owners = {tid for k, _, tid in approvals if k == 'delegate_agent'}
        self.assertEqual(len(owners), 1)
        self.assertEqual({tid for _, _, tid in approvals+events}, owners)
        jobs = [j for j in self.request('agents.list') if j['parent'] == ('' if foreground else 'leader')]
        if foreground:
            for job in jobs:
                self.assertEqual(job['project'], 'p')
                self.assertFalse(job['ordinary'])
                self.assertEqual(job['forkSource'], 'chat1')
                self.assertEqual(job['forkThrough'], -1)
        if case == 'deny':
            self.assertEqual(result['status'], 'denied')
            self.assertEqual((len(approvals), jobs, calls), (3, [], []))
            return
        self.assertCountEqual(calls, tasks)
        self.assertEqual(len(jobs), count)
        self.assertTrue(any(k == 'agent.children' and o['running'] == count for k, o, _ in events))
        if case == 'deadline':
            self.assertTrue(1.5 < elapsed < 5, (elapsed, result))
            self.assertTrue(all(j['state'] == 'cancelled' for j in jobs), jobs)
            self.assertNotEqual(result['status'], 'completed')
            return
        self.assertEqual(result['status'], 'completed', result)
        by_id = {j['id']: j for j in jobs}
        self.assertEqual([by_id[r['child']]['task'] for r in receipts], tasks)
        if case in ('cancel', 'failed'):
            expected = 'cancelled' if case == 'cancel' else 'failed'
            self.assertEqual(receipts[0]['status'], expected)
            self.assertEqual(by_id[receipts[0]['child']]['state'], expected)
            self.assertEqual([r['text'] for r in receipts[1:]], tasks[1:])
            self.assertTrue(all(r['status'] == 'completed' for r in receipts[1:]))
            return
        self.assertEqual(len(approvals), 2*count)
        self.assertEqual(len(edits), count)
        for path in set(paths):
            winner = (self.work/path).read_text()
            self.assertIn(winner, tasks)
            self.assertEqual(paths[tasks.index(winner)], path)
            self.assertEqual(edits[winner]['status'], 'written')
            self.assertEqual(edits[winner]['sha256'], digest(winner))
        for task, receipt in edits.items():
            if receipt.get('status') != 'written':
                self.assertEqual(receipt['error'], 'file_version_conflict')
                self.assertIs(receipt['effectApplied'], False)
        self.assertEqual(sum(r.get('status') == 'written' for r in edits.values()), len(set(paths)))
        with sqlite3.connect(self.state/'conversations.sqlite') as db:
            self.assertEqual(db.execute("SELECT count(*) FROM agent_jobs WHERE state IN ('waiting','running','queued','cancel_requested')").fetchone()[0], 0)
        print('PASS', case, 'HTTP barrier', count, 'read receipts', count, 'written', len(set(paths)),
              'stale refused', count-len(set(paths)), flush=True)


if __name__ == '__main__':
    unittest.main(argv=[sys.argv[0], *sys.argv[2:]], verbosity=2)
