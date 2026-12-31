"""真实回环和独立数据库测试，嵌套并行必须交出父租约并受相同预算约束。"""
import ctypes as C
import http.server
import json
import os
from pathlib import Path
import sqlite3
import sys
import threading
import time
import unittest
import macos_parallel_budget as budget
from macos_pair_tools import lib, Hooks, Cancel, Event, Approve, Model, encode, take, digest, call


class Managed(unittest.TestCase):
    setUp = budget.Group.setUp
    configure = budget.Group.configure
    request = budget.Group.request

    def test_nested_parallel(self):
        self.exercise('nested')

    def test_one_denied(self):
        self.exercise('deny')

    def test_exhausted(self):
        self.exercise('exhausted')

    def test_nested_no_escalation(self):
        self.exercise('escalation')

    def test_foreground_nested(self):
        self.exercise('foreground')

    def test_last_shared_slot(self):
        self.exercise('contended')

    def exercise(self, case):
        tasks = ['BRANCH-LEFT', 'BRANCH-RIGHT']
        leafs = ['EXPLAIN-LEFT', 'EXPLAIN-RIGHT']
        total = 2 if case == 'exhausted' else 3 if case == 'contended' else 4
        self.configure(2, total, 24)
        server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Model)
        server.errors = []
        listener = threading.Thread(target=server.serve_forever, kwargs={'poll_interval': .02}, daemon=True)
        self.addCleanup(server.server_close)
        self.addCleanup(listener.join, 2)
        self.addCleanup(server.shutdown)
        branches = threading.Barrier(2, timeout=6)
        grandchildren = threading.Barrier(2, timeout=6)
        visits, results, events, approvals, child_results = [], [], [], [], []

        def respond(request):
            ms = request['messages']
            task = next(m['content'] for m in reversed(ms) if m['role'] == 'user')
            last = ms[-1]
            tools = {x['function']['name']: x['function'] for x in request.get('tools', [])}
            if task == 'leader':
                if last['role'] == 'user':
                    spec = tools['delegate_parallel']['parameters']['properties']
                    self.assertIn('managed', spec['tools']['enum'])
                    return call('pair', 'delegate_parallel', tasks=tasks, tools='managed')
                self.assertEqual(last['tool_call_id'], 'pair')
                results.extend(json.loads(last['content']))
                return dict(role='assistant', content='汇总本次实际回执')
            if task in leafs:
                self.assertFalse(tools, tools.keys())
                visits.append(task)
                if case in ('nested', 'foreground'):
                    grandchildren.wait()
                    # 两个孙任务都进入真实请求时，宿主应已观察到交出执行槽的直接上级。
                    # 单靠收尾轮询可能漏掉很短的并行区间。
                    self.assertTrue(any(k == 'agent.children' and v['waiting'] == v['running'] == 2
                                        for k, v, _ in events), [v for k,v,_ in events if k == 'agent.children'])
                return dict(role='assistant', content='TEXT-' + task)
            idx = tasks.index(task)
            self.assertFalse({'exec', 'host_exec', 'ssh_exec', 'delegate_parallel', 'workflow'} & tools.keys())
            self.assertTrue({'read_file', 'write_file'} <= tools.keys(), tools.keys())
            if last['role'] == 'user':
                visits.append(task)
                branches.wait()
                if case == 'exhausted':
                    self.assertNotIn('delegate_agent', tools)
                    return dict(role='assistant', content='no nested quota')
                self.assertEqual(set(tools['delegate_agent']['parameters']['properties']), {'task'})
                if case == 'escalation':
                    return call('leaf' + str(idx), 'delegate_agent', task=leafs[idx], profile='foreign', revision=0)
                return call('leaf' + str(idx), 'delegate_agent', task=leafs[idx])
            self.assertEqual(last['tool_call_id'], 'leaf' + str(idx))
            child_results.append(last['content'])
            if case == 'contended' and task not in [tasks[leafs.index(v)] for v in visits if v in leafs]:
                self.assertIn('No child request sent', last['content'])
            elif case != 'escalation':
                receipt = json.loads(last['content'])
                self.assertEqual(receipt['status'], 'completed')
                self.assertEqual(receipt['text'], 'TEXT-' + leafs[idx])
            return dict(role='assistant', content='child-' + task)

        server.respond = respond
        listener.start()
        model = dict(id='test', name='fixture', endpoint=f'http://127.0.0.1:{server.server_port}/v1',
                     model='nested', protocolName='chat', maxOutput=512, authentication='none')
        rev = self.request('config.save', revision=0, models=[model], providers=[])['revision']
        self.request('projects.create', id='p', name='p', path=str(self.work), instructions='',
                     model='test', policy='ask', context=[])
        if case == 'foreground':
            self.assertTrue(lib.dc_add_chat(self.db, b'source', b'Source', os.fsencode(self.work)))
            self.request('chats.update', id='source', field='model', value='test')
            self.request('chats.update', id='source', field='project', value='p')
        else:
            self.request('agents.create', id='leader', project='p', model='test', task='leader',
                         revision=rev, chat='', parent='')
        cfg = self.request('config.model', id='test', revision=rev)
        cfg.update(stream=False, desktop_tools='ask')

        @Event
        def event(_, key, raw):
            if key.startswith(b'agent.children') or key == b'agent.approval':
                events.append((key.decode(), json.loads(raw), threading.get_ident()))

        @Approve
        def approve(_, key, raw):
            obj = json.loads(raw)
            approvals.append((key.decode(), obj, threading.get_ident()))
            if key != b'delegate_agent':
                return 0
            if obj in [dict(task=t, tools='managed') for t in tasks]:
                return int(obj == dict(task=tasks[len(approvals)-1], tools='managed') if len(approvals) <= 2 else False)
            return int(case not in ('escalation', 'exhausted') and obj in
                       [dict(task=t) for t in leafs if case != 'deny' or t != leafs[0]])

        hooks = Hooks(None, event, approve, Cancel(lambda _: 0))
        if case == 'foreground':
            vault = (C.c_void_p*3)()
            result = take(lib.dc_run_message_with_vault(self.db, b'source', encode(cfg), b'leader',
                          C.byref(hooks), b'', None, None, vault))
        else:
            result = take(lib.dc_agent_execute(self.db, b'leader', encode(cfg), b'', C.byref(hooks)))
        if server.errors:
            raise server.errors[0]
        self.assertEqual(result['status'], 'completed', result)
        expected = [] if case in ('escalation', 'exhausted') else leafs[1:] if case == 'deny' else leafs
        if case == 'contended':
            expected = [v for v in visits if v in leafs]
            self.assertEqual(len(expected), 1)
        self.assertCountEqual(visits, tasks + expected)
        self.assertEqual(len(approvals), 2 if not expected else 4)
        self.assertEqual(len({tid for _, _, tid in approvals + events}), 1)
        self.assertEqual(len(results), 2)
        jobs = self.request('agents.list')
        self.assertTrue(all(j['state'] in ('succeeded', 'failed', 'cancelled') for j in jobs), jobs)
        by_task = {j['task']: j for j in jobs}
        for leaf in expected:
            self.assertEqual(by_task[leaf]['parent'], by_task[tasks[leafs.index(leaf)]]['id'])
            self.assertEqual(by_task[leaf]['state'], 'succeeded')
        self.assertTrue(any(k == 'agent.children' and sum(v.values()) == 2+len(expected)
                            for k, v, _ in events))
        self.assertTrue(all(v['running'] <= 2 for k, v, _ in events if k == 'agent.children'))
        if case in ('nested', 'foreground'):
            self.assertEqual(len(child_results), 2)
            self.assertTrue(any(k == 'agent.children' and v['waiting'] == v['running'] == 2
                                for k, v, _ in events))
        if case == 'foreground':
            with sqlite3.connect(self.state / 'conversations.sqlite') as db:
                rows = db.execute("SELECT job, run FROM agent_ordinary_delegations").fetchall()
            self.assertCountEqual([r[0] for r in rows], [j['id'] for j in jobs])
            self.assertEqual(len(set(r[1] for r in rows)), 1)
        if case == 'deny':
            self.assertEqual([r['status'] for r in results], ['denied', 'completed'])
        print('PASS', case, 'branch and nested HTTP barriers, ordered responses, approvals', len(approvals),
              'executed', sorted(visits), flush=True)


if __name__ == '__main__':
    unittest.main(argv=[sys.argv[0], *sys.argv[2:]], verbosity=2)
