"""本机共享 C 库的跨项目执行槽争用。回环服务只请求预定委派和隔离项目内的只读文件。"""
from collections import Counter
import ctypes as C
import http.server
import json
import os
from pathlib import Path
import subprocess
import sys
import threading
import time
import traceback
import unittest

import macos_parallel_budget as budget
from macos_pair_tools import Approve, Cancel, Event, Hooks, Model, call, digest, encode, lib, take


def park_observer(folder, store, callback):
    # 仅观察本例父连接的 SQL 完成通知，不改库、事务或调度路径。使用仓库自己的头文件，
    # 不猜测 dc_store 布局。屏障只能在真实的交槽事务提交、写锁释放后触发一次。
    adapter = folder/'watch.dylib'
    prefix = Path(os.environ.get('JSON_C_PREFIX', '/opt/homebrew/opt/json-c'))
    subprocess.run(['xcrun', 'clang', '-std=c11', '-Wall', '-Wextra', '-Werror', '-dynamiclib',
                    '-I.', '-Iinclude', '-I'+str(prefix/'include'), '-x', 'c', '-', '-lsqlite3', '-o', str(adapter)],
                   text=True, check=True, cwd=Path(__file__).resolve().parents[1], input=r"""
#include "desktop/internal.h"
#include <string.h>
static int pending;
static void (*gate)(void);
static int observed(unsigned event, void *db, void *statement, void *elapsed){
    (void)event;
    (void)elapsed;
    const char *sql=sqlite3_sql(statement);
    if(!sql||!gate)return 0;
    const char *park="UPDATE agent_jobs SET state='waiting' WHERE";
    if(!strncmp(sql,park,strlen(park)))pending=1;
    if(pending&&!strcmp(sql,"ROLLBACK"))pending=0;
    if(pending&&!strcmp(sql,"COMMIT")&&sqlite3_get_autocommit(db)&&
       sqlite3_txn_state(db,"main")==SQLITE_TXN_NONE){
        void (*callback)(void)=gate;
        gate=NULL;
        callback();
    }
    return 0;
}
int watch(dc_store *store, void (*callback)(void)){
    gate=callback;
    pending=0;
    return sqlite3_trace_v2(store->db,callback?SQLITE_TRACE_PROFILE:0,callback?observed:NULL,store->db);
}
""")
    watch = C.CDLL(str(adapter)).watch
    signal = C.CFUNCTYPE(None)(callback)
    watch.argtypes, watch.restype = [C.c_void_p, C.c_void_p], C.c_int
    assert watch(store, signal) == 0

    def close():
        assert signal and watch(store, None) == 0

    return close


class Local(Model):
    def log_message(self, *_):
        pass

    def do_POST(self):
        if self.path != '/v1/chat/completions' or 'Authorization' in self.headers:
            self.server.errors.append('请求超出回环夹具范围')
            self.send_error(400)
            return
        super().do_POST()


class Capacity(unittest.TestCase):
    setUp = budget.Group.setUp
    configure = budget.Group.configure
    request = budget.Group.request

    def exercise(self, kind, mode):
        single = kind == 'single'
        nested = kind == 'nested'
        children = ['first'] if single else ['first', 'second']
        leaves = {t: 'leaf-'+t for t in children} if nested else {}
        tool = 'delegate_agent' if single else 'delegate_parallel'
        scope = 'managed' if nested else 'project'
        proposal = dict(task=children[0]) if single else dict(tasks=children, tools=scope)
        permissions = [dict(task=t) if single else dict(task=t, tools=scope) for t in children]
        documents = {t: '只能读取 '+t for t in children}
        for task, text in documents.items():
            (self.work/(task+'.txt')).write_text(text)
        early = mode.startswith('pre-')
        short_deadline = mode in ('timeout', 'pre-timeout')
        self.configure(2, 8, 3 if short_deadline else 20)
        server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Local)
        self.addCleanup(server.server_close)
        server.errors = []
        model = dict(id='local', name='local', model='fixture', protocolName='chat',
                     endpoint=f'http://127.0.0.1:{server.server_port}/v1', maxOutput=512, authentication='none')
        rev = self.request('config.save', revision=0, providers=[], models=[model])['revision']
        cfg = self.request('config.model', id='local', revision=rev)
        cfg.update(stream=False, desktop_tools='readOnly', desktop_file_profile='dsh-rc3')
        pin = mode not in ('cancel-queued', 'release-first')
        roots = ['owner', 'holder'] + (['rival'] if pin else [])
        stores = {}
        for name in roots:
            path = self.work if name == 'owner' else self.root/name
            if name != 'owner':
                path.mkdir(mode=0o700)
            self.request('projects.create', id=name, name=name, path=str(path), instructions='',
                         model='local', policy='ask', context=[])
            self.request('agents.create', id=name, task=name, project=name, model='local', revision=rev)
            stores[name] = lib.dc_open_agent_worker(self.db)
            self.assertTrue(stores[name])
            self.addCleanup(lib.dc_close, stores[name])
        entered = {name: threading.Event() for name in roots}
        release = {name: threading.Event() for name in roots}
        child_read, go, pinned, stopped, done = (threading.Event() for _ in range(5))
        parked, dispatched = threading.Event(), threading.Event()
        overlap = threading.Barrier(2, timeout=6)
        answers, requests, reads, results, leaf_results = {}, [], {}, [], {}
        approvals, origins, snapshots, details, errors = [], [], [], [], []

        if early:
            def handoff():
                parked.set()
                if not dispatched.wait(5):
                    errors.append('未在交槽后观察到第二个独立根任务')
            self.addCleanup(park_observer(self.root, stores['owner'], handoff))

        def rows():
            return {j['task']: j for j in self.request('agents.list')}

        def states():
            return {t: j['state'] for t, j in rows().items()}

        def respond(request):
            messages = request['messages']
            task = next(m['content'] for m in reversed(messages) if m['role'] == 'user')
            last = messages[-1]
            tools = {x['function']['name'] for x in request.get('tools', [])}
            if last['role'] == 'user':
                assert task not in requests, requests
                requests.append(task)
            if task in roots:
                if last['role'] == 'user':
                    entered[task].set()
                    assert release[task].wait(12)
                    if task == 'owner':
                        assert tool in tools and 'workflow' not in tools, tools
                        if early:
                            return call('before', 'read_file', path=children[0]+'.txt')
                        return call('fixed', tool, **proposal)
                    return dict(role='assistant', content='slot released')
                if early and task == 'owner' and last['tool_call_id'] == 'before':
                    record = json.loads(last['content'])
                    assert record['sha256'] == digest(documents[children[0]]) and record['path'] == children[0]+'.txt'
                    return call('fixed', tool, **proposal)
                assert task == 'owner' and last['tool_call_id'] == 'fixed'
                assert not pin or release['rival'].is_set(), '未释放执行槽，父级已继续模型请求'
                data = json.loads(last['content'])
                results.extend([data] if single else data)
                return dict(role='assistant', content='owner resumed')
            if task in leaves.values():
                assert not tools and last['role'] == 'user', tools
                return dict(role='assistant', content='answer-'+task)
            assert task in children and 'read_file' in tools, (task, tools)
            assert not tools.intersection({'write_file', 'patch_file', 'write', 'edit'}), tools
            if last['role'] == 'user':
                return call('read-'+task, 'read_file', path=task+'.txt')
            data = json.loads(last['content'])
            if last['tool_call_id'] == 'read-'+task:
                assert data['path'] == task+'.txt' and data['text'] == documents[task]
                assert task not in reads and data['sha256'] == digest(documents[task])
                reads[task] = data['sha256']
                child_read.set()
                if mode == 'release-first':
                    # 第一笔读回执保持在栅栏上，另一个根级任务交还槽后，第二笔必须能到达。
                    overlap.wait()
                else:
                    assert go.wait(6)
                if nested:
                    assert 'delegate_agent' in tools
                    return call('leaf-'+task, 'delegate_agent', task=leaves[task])
            else:
                assert nested and last['tool_call_id'] == 'leaf-'+task
                assert data['status'] == 'completed' and data['text'] == 'answer-'+leaves[task]
                leaf_results[task] = data['child']
            return dict(role='assistant', content='read-'+task)

        server.respond = respond
        listener = threading.Thread(target=server.serve_forever, kwargs={'poll_interval': .02}, daemon=True)
        listener.start()
        self.addCleanup(listener.join, 2)
        self.addCleanup(server.shutdown)

        @Event
        def event(_, key, raw):
            try:
                if key == b'agent.approval':
                    origins.append(json.loads(raw))
                if key == b'agent.children.states':
                    details.append(json.loads(raw))
                if key == b'agent.children':
                    data = json.loads(raw)
                    snapshots.append(data)
                    if pin and not early and not pinned.is_set() and data['succeeded'] == len(children)+len(leaves):
                        # 原子进度查询结束后才触发另一个项目，等它真正进入模型请求再让父级恢复。
                        threads['rival'].start()
                        assert entered['rival'].wait(5)
                        pinned.set()
            except BaseException:
                errors.append(traceback.format_exc())

        @Approve
        def decide(_, key, raw):
            try:
                # 只授予这次固定夹具的单次委派。文件变更、命令及任意额外动作一律不授权。
                assert key == b'delegate_agent'
                data, origin = json.loads(raw), origins[-1]
                assert origin['project'] == 'owner' and origin['generation'] > 0
                if origin['job'] == 'owner':
                    assert data == permissions[len(approvals)]
                else:
                    assert nested and origin['job'].startswith('child-')
                    assert data == dict(task=leaves[origin['task']])
                assert data not in approvals
                approvals.append(data)
                return 1
            except BaseException:
                errors.append(traceback.format_exc())
                return 0

        hooks = Hooks(None, event, decide, Cancel(lambda _: int(stopped.is_set())))

        def execute(name):
            try:
                answers[name] = take(lib.dc_agent_execute(stores[name], name.encode(), encode(cfg), b'',
                                     C.byref(hooks) if name == 'owner' else None))
            except BaseException:
                errors.append(traceback.format_exc())
            finally:
                if name == 'owner':
                    done.set()

        threads = {t: threading.Thread(target=execute, args=(t,)) for t in roots}
        try:
            start = time.monotonic()
            threads['owner'].start()
            assert entered['owner'].wait(5), (answers, errors, server.errors)
            if short_deadline:
                # 同一身份的各根任务共享配置，错开开始时刻，令被测父级先到期。
                assert not done.wait(.85)
            threads['holder'].start()
            assert entered['holder'].wait(5)
            release['owner'].set()
            if early:
                assert parked.wait(5), (answers, states(), errors, server.errors)
                threads['rival'].start()
                assert entered['rival'].wait(4)
                pinned.set()
                dispatched.set()
            else:
                assert child_read.wait(5), (answers, states(), errors, server.errors)
            occupied = states()
            print('hold', kind, mode, occupied, 'reads', reads, flush=True)
            assert occupied['owner'] == 'waiting' and occupied['holder'] == 'running'
            if early:
                assert all(occupied[t] == 'queued' for t in children) and not reads
            else:
                assert sorted(occupied[t] for t in children) == (['running'] if single else ['queued', 'running'])
                assert len(reads) == 1
            initial = rows()
            omitted = None
            if mode == 'cancel-queued':
                omitted, = [t for t in children if occupied[t] == 'queued']
                self.request('agents.cancel', id=initial[omitted]['id'])
                assert states()[omitted] == 'cancelled'
            elif mode == 'release-first':
                release['holder'].set()
            go.set()
            if pin:
                assert pinned.wait(5), (answers, states(), details, errors, server.errors)
                premature = done.wait(.25)
                waiting = states()
                print('pinned', kind, mode, waiting, 'returned', premature, flush=True)
                assert not premature and not results and waiting['owner'] == 'waiting'
                assert waiting['holder'] == waiting['rival'] == 'running'
                if early:
                    assert all(waiting[t] == 'queued' for t in children) and not reads
                if mode in ('interrupt', 'pre-interrupt'):
                    call_id = initial['owner']['generation']
                    for project, generation in [('holder', call_id), ('owner', call_id+1)]:
                        assert self.request('agents.interruptRun', ok=False, project=project,
                                            id='owner', generation=generation) == 'agent_interrupt_stale'
                    assert not done.is_set() and states()['owner'] == 'waiting'
                    assert self.request('agents.interruptRun', project='owner', id='owner',
                                        generation=call_id)['accepted']
                elif mode in ('cancel-parent', 'pre-cancel-parent'):
                    self.request('agents.cancel', id='owner')
                elif mode in ('cancel-hook', 'pre-cancel-hook'):
                    stopped.set()
                elif not short_deadline:
                    if mode == 'cancel-holder':
                        self.request('agents.cancel', id='rival')
                    release['rival'].set()
            assert done.wait(5), (states(), answers, errors, server.errors)
            elapsed = time.monotonic()-start
            final = rows()
            print('settled', kind, mode, round(elapsed, 3), states(), 'outcome', answers.get('owner'),
                  'details', details, 'reads', reads, 'requests', requests, flush=True)
            assert not errors and not server.errors, (errors, server.errors)
            never_claimed = early and mode != 'pre-resume'
            active = [] if never_claimed else [t for t in children if t != omitted]
            if never_claimed:
                assert all(final[t]['state'] == 'cancelled' and not final[t]['generation'] for t in children)
            if early:
                chat = final['owner']['chat']
                receipt, = self.request('tools.list', chat=chat, query='read_file')['items']
                saved = self.request('tools.detail', chat=chat, id=receipt['id'])
                assert saved['stage'] == 'committed' and json.loads(saved['result'])['sha256'] == digest(documents[children[0]])
            assert len(approvals) == len(children)+len(leaf_results)
            self.assertCountEqual(requests, roots+active+[leaves[t] for t in active if nested])
            assert set(reads) == set(active) and len(leaf_results) == (len(active) if nested else 0)
            for t in active:
                row = final[t]
                assert row['state'] == 'succeeded' and row['outcome'] == 'completed', row
                assert row['parent'] == 'owner' and row['generation'] > 0 and not row.get('effectFailure')
                receipt, = self.request('tools.list', chat=row['chat'], query='read_file')['items']
                saved = self.request('tools.detail', chat=row['chat'], id=receipt['id'])
                assert saved['stage'] == 'committed' and json.loads(saved['result'])['sha256'] == reads[t]
                if nested:
                    leaf = final[leaves[t]]
                    assert leaf['state'] == 'succeeded' and leaf['parent'] == row['id']
                    assert leaf_results[t] == leaf['id']
            assert {p.name: p.read_text() for p in self.work.iterdir()} == {t+'.txt': v for t,v in documents.items()}
            assert final['owner']['generation'] == initial['owner']['generation']
            assert final['owner']['outcome'] == answers['owner']['status']
            if mode != 'release-first':
                assert final['holder']['state'] == 'running'
            if never_claimed or mode in ('cancel-parent', 'cancel-hook', 'interrupt', 'timeout'):
                assert not results and final['rival']['state'] == 'running'
                assert final['owner']['state'] in ('failed', 'cancelled')
                assert answers['owner']['status'] in ('unknown', 'cancelled', 'timeout')
                if short_deadline:
                    assert 2.9 <= elapsed < 4.5
            else:
                assert answers['owner']['status'] == 'completed' and final['owner']['state'] == 'succeeded'
                if omitted:
                    # 回合有返回值，但未完成的动作要同时出现在可见摘要与持久化结果。
                    assert final['owner']['effectFailure'] == answers['owner']['effectFailure'] == 'execution_failed'
                    assert all(s in answers['owner']['text'] for s in ('任务未完成', '1/2', '取消 1'))
                else:
                    assert not final['owner'].get('effectFailure') and not answers['owner'].get('effectFailure')
                assert [r['child'] for r in results] == [final[t]['id'] for t in children]
                for t, receipt in zip(children, results):
                    if t == omitted:
                        assert receipt['status'] == final[t]['state'] == 'cancelled'
                    else:
                        assert receipt['status'] == 'completed' and receipt['text'] == 'read-'+t
            assert snapshots and len(snapshots) == len(details)
            for data, statuses in zip(snapshots, details):
                assert data['running'] <= (2 if mode == 'release-first' else 1)
                counts = Counter('running' if v == 'cancel_requested' else v for v in statuses)
                assert set(counts) <= set(data) and {k: counts[k] for k in data} == data
            # 父级恢复中断不能把早已核验的真实子任务改报为结果未知。
            self.assertCountEqual(details[-1], [j['state'] for t,j in final.items() if t not in roots])
        finally:
            if not done.is_set():
                stopped.set()
            dispatched.set()
            go.set()
            for flag in release.values():
                flag.set()
            for thread in threads.values():
                if thread.ident is not None:
                    thread.join(14)
                    self.assertFalse(thread.is_alive(), thread.name)
        assert answers['holder']['status'] == 'completed'
        if pin:
            assert answers['rival']['status'] == ('cancelled' if mode == 'cancel-holder' else 'completed')
        assert set(states().values()) <= {'succeeded', 'failed', 'cancelled'}
        assert not server.errors and not errors, (server.errors, errors)
        print('PASS', kind, mode, 'grants', len(approvals), 'read receipts', len(reads), flush=True)

    def foreground(self, count, mode):
        # 前台聊天自身不消耗任务槽。两个独立项目都已取得真实读取回执后才让前台提出纯文本委派。
        holders = ['east', 'west']
        tasks = ['child-a', 'child-b'][:count]
        self.configure(2, 8, 3 if mode == 'timeout' else 20)
        server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Local)
        self.addCleanup(server.server_close)
        server.errors = []
        origin = f'http://127.0.0.1:{server.server_port}/v1'
        model = dict(id='local', name='local', model='fixture', protocolName='chat',
                     endpoint=origin, maxOutput=512, authentication='none')
        rev = self.request('config.save', revision=0, providers=[], models=[model])['revision']
        cfg = self.request('config.model', id='local', revision=rev)
        cfg.update(stream=False, desktop_tools='readOnly', desktop_file_profile='dsh-rc3')
        assert lib.dc_add_chat(self.db, b'source', b'Owner', bytes(self.work))
        stores = {}
        for name in holders+['control']:
            if name in holders:
                path = self.root/name
                path.mkdir(mode=0o700)
                (path/'fixture.txt').write_text(name)
                self.request('projects.create', id=name, name=name, path=str(path), instructions='',
                             model='local', policy='ask', context=[])
                self.request('agents.create', id=name, task=name, project=name, model='local', revision=rev)
            stores[name] = lib.dc_open_agent_worker(self.db)
            assert stores[name]
            self.addCleanup(lib.dc_close, stores[name])
        barrier = threading.Barrier(3, timeout=6)
        release = {t: threading.Event() for t in holders+['source']}
        ready, queued, cancel, done = (threading.Event() for _ in range(4))
        answers, grants, visits, results, details, reads, errors = {}, [], [], [], [], [], []

        def rows():
            return {j['task']: j for j in self.request('agents.list', db=stores['control'])}

        def respond(request):
            messages = request['messages']
            task = next(m['content'] for m in reversed(messages) if m['role'] == 'user')
            last = messages[-1]
            tools = {x['function']['name'] for x in request.get('tools', [])}
            if task in holders:
                if last['role'] == 'user':
                    assert 'read_file' in tools
                    return call('read', 'read_file', path='fixture.txt')
                record = json.loads(last['content'])
                assert record['text'] == task and record['sha256'] == digest(task)
                reads.append(task)
                barrier.wait()
                assert release[task].wait(10)
                return dict(role='assistant', content='holder complete')
            if task == 'source':
                if last['role'] == 'user':
                    assert 'delegate_agent' in tools and 'workflow' not in tools, tools
                    ready.set()
                    assert release[task].wait(6)
                    if count == 1:
                        return call('fixed', 'delegate_agent', task=tasks[0])
                    return call('fixed', 'delegate_parallel', tasks=tasks)
                assert last['tool_call_id'] == 'fixed'
                data = json.loads(last['content'])
                results.extend([data] if count == 1 else data)
                return dict(role='assistant', content='foreground complete')
            assert task in tasks and not tools and last['role'] == 'user'
            assert release['west'].is_set() and task not in visits
            visits.append(task)
            return dict(role='assistant', content='answer-'+task)

        server.respond = respond
        listener = threading.Thread(target=server.serve_forever, kwargs={'poll_interval': .02}, daemon=True)
        listener.start()
        self.addCleanup(listener.join, 2)
        self.addCleanup(server.shutdown)

        @Event
        def event(_, name, data):
            if name == b'agent.children.states':
                details.append(json.loads(data))
                if details[-1] == ['queued']*count:
                    queued.set()

        @Approve
        def decide(_, name, data):
            if name != b'delegate_agent' or len(grants) >= count:
                errors.append(name)
                return 0
            task = tasks[len(grants)]
            if json.loads(data) != dict(task=task):
                errors.append(data)
                return 0
            grants.append(task)
            return 1

        hooks = Hooks(None, event, decide, Cancel(lambda _: int(cancel.is_set())))

        def execute(name):
            try:
                if name == 'source':
                    vault = (C.c_void_p*3)()
                    # 只有前台手工审批模式向模型公布委派。占槽项目仍为只读，叶子没有工具。
                    settings = dict(cfg, desktop_tools='ask')
                    ptr = lib.dc_run_message_with_vault(self.db, b'source', encode(settings), b'source',
                                                        C.byref(hooks), b'', None, None, vault)
                else:
                    ptr = lib.dc_agent_execute(stores[name], name.encode(), encode(cfg), b'', None)
                answers[name] = take(ptr)
            except BaseException:
                errors.append(traceback.format_exc())
            finally:
                if name == 'source':
                    done.set()

        threads = {t: threading.Thread(target=execute, args=(t,)) for t in release}
        try:
            start = time.monotonic()
            threads['source'].start()
            assert ready.wait(4), (answers, errors, server.errors)
            if mode == 'timeout':
                assert not done.wait(.85)
            for holder in holders:
                threads[holder].start()
            barrier.wait()
            release['source'].set()
            assert queued.wait(4), (answers, details, errors, server.errors)
            assert not done.wait(.2) and not visits
            occupied = rows()
            assert all(occupied[t]['state'] == 'queued' and occupied[t]['generation'] == 0 for t in tasks)
            assert all(occupied[t]['state'] == 'running' for t in holders)
            if mode == 'cancel-queued':
                self.request('agents.cancel', id=occupied[tasks[0]]['id'], db=stores['control'])
            if mode == 'cancel-hook':
                cancel.set()
            elif mode == 'resume' or (mode == 'cancel-queued' and count == 2):
                release['west'].set()
            assert done.wait(5), (rows(), errors, server.errors)
            elapsed = time.monotonic()-start
            final = rows()
            print('foreground', count, mode, round(elapsed, 3), 'holders', reads, 'requests', visits,
                  'snapshots', details, 'result', answers.get('source'), flush=True)
            assert not errors and not server.errors, (errors, server.errors)
            assert final['east']['state'] == 'running' and grants == tasks
            expected = tasks if mode == 'resume' else tasks[1:] if mode == 'cancel-queued' else []
            self.assertCountEqual(visits, expected)
            for t in tasks:
                assert final[t]['ordinary'] and final[t]['forkSource'] == 'source' and final[t]['policy'] == 'noTools'
                assert final[t]['state'] == ('succeeded' if t in expected else 'cancelled')
                assert (final[t]['generation'] > 0) == (t in expected)
            assert details[-1] == [final[t]['state'] for t in tasks]
            if mode in ('resume', 'cancel-queued'):
                assert answers['source']['status'] == 'completed', answers
                assert [r['child'] for r in results] == [final[t]['id'] for t in tasks]
                assert [r['status'] for r in results] == ['completed' if t in expected else 'cancelled' for t in tasks]
            else:
                assert final['west']['state'] == 'running'
                if mode == 'timeout':
                    assert 2.9 <= elapsed < 4.5
                if answers['source']['status'] == 'completed':
                    assert mode == 'timeout' and len(results) == count
                    assert all(r['status'] == 'cancelled' for r in results)
                    assert '任务未完成' in answers['source']['text']
                else:
                    assert answers['source']['status'] in ('cancelled', 'timeout', 'unknown')
        finally:
            cancel.set()
            for flag in release.values():
                flag.set()
            for thread in threads.values():
                if thread.ident is not None:
                    thread.join(12)
                    self.assertFalse(thread.is_alive())
        self.assertCountEqual(reads, holders)
        assert all(answers[t]['status'] == 'completed' for t in holders)
        assert not errors and not server.errors
        print('PASS foreground', count, mode, 'queued', count, 'dispatched', len(visits), flush=True)


for shape in ('single', 'pair', 'nested'):
    cases = ['resume', 'cancel-holder', 'cancel-parent', 'cancel-hook', 'interrupt', 'timeout']
    if shape != 'single':
        cases += ['cancel-queued', 'release-first']
    cases += ['pre-resume', 'pre-interrupt', 'pre-cancel-parent', 'pre-cancel-hook', 'pre-timeout']
    for scenario in cases:
        setattr(Capacity, 'test_'+shape+'_'+scenario.replace('-', '_'),
                lambda self, k=shape, m=scenario: self.exercise(k, m))

for size in (1, 2):
    for scenario in ('resume', 'cancel-queued', 'cancel-hook', 'timeout'):
        setattr(Capacity, 'test_foreground_'+str(size)+'_'+scenario.replace('-', '_'),
                lambda self, n=size, m=scenario: self.foreground(n, m))


if __name__ == '__main__':
    unittest.main(argv=[sys.argv[0], *sys.argv[2:]], verbosity=2)
