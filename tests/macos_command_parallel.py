"""签名 Command 的前台并行项目工具。真实读取后同步、写入和冲突均通过产品核验。"""
import json
import os
import select
import sys
import threading
import time
from cli_desktop_collab import Store
from macos_command_product import answer, digest, project, tool


def exercise(case, mode):
    tasks = ['评审甲', '评审乙']
    names = ['shared.txt'] * 2 if mode == 'same' else ['left.txt', 'right.txt']
    for path in set(names):
        (case.work / path).write_text('start')
    question = '请并行核对两个文件，读取后按版本更新。如冲突保留先前修改。'
    work = threading.Barrier(2, timeout=12)
    reads = threading.Barrier(2, timeout=12)
    ready = threading.Event()
    release = threading.Event()
    replies, edits, seen, initial = [], {}, {}, {}
    control = Store.__new__(Store)
    control.argv, control.base = case.argv, case.base

    def respond(messages, tools):
        last = messages[-1]
        prompt = next(m['content'] for m in reversed(messages) if m['role'] == 'user')
        if prompt == question:
            if last['role'] == 'user':
                schema = tools['delegate_parallel']['parameters']['properties']
                assert schema['tasks']['maxItems'] == 2 and 'project' in schema['tools']['enum']
                return tool('approved-group', 'delegate_parallel', tasks=tasks, tools='project')
            assert last['tool_call_id'] == 'approved-group'
            replies.extend(json.loads(last['content']))
            assert len(replies) == 2
            print('PARENT-RECEIPT', replies, flush=True)
            # 刻意让模型谎报部分成功，以验证宿主结果以真实的子任务回执为准。
            result = {'same': '两项均已完成。', 'separate': '两个不同文件写入完成。',
                      'cancel': '两项均已完成。', 'failure': '两项均已完成。'}
            return answer(result[mode])
        assert prompt in tasks and not {'delegate_agent', 'delegate_parallel', 'shell', 'workflow'} & tools.keys()
        assert 'read_file' in tools and 'write_file' in tools
        index = tasks.index(prompt)
        path = names[index]
        if last['role'] == 'user':
            assert index not in initial
            initial[index] = time.monotonic_ns()
            work.wait()
            ready.set()
            assert release.wait(16)
            if index == 0 and mode == 'failure':
                return 400
            if index == 0 and mode == 'cancel':
                return answer('取消后返回的旧结果')
            return tool(f'read-{index}', 'read_file', path=path)
        result = json.loads(last['content'])
        if last['tool_call_id'] == f'read-{index}':
            assert index not in seen and result['text'] == 'start' and result['sha256'] == digest('start')
            assert path == result['path']
            seen[index] = result
            if mode in ('same', 'separate'):
                reads.wait()
            return tool(f'write-{index}', 'write_file', path=path, expected_sha256=result['sha256'], text=prompt)
        assert last['tool_call_id'] == f'write-{index}' and index not in edits
        edits[index] = result
        print('WRITE-RECEIPT', prompt, result, flush=True)
        if result.get('status') == 'written':
            assert result['sha256'] == digest(prompt) and (case.work / path).read_text() == prompt
            return answer('已更新 ' + prompt)
        assert mode == 'same' and result['error'] == 'file_version_conflict' and result['effectApplied'] is False
        return answer('版本冲突，未执行写入。')

    case.respond = respond
    with case.owner() as owner:
        task = case.follow('project-' + mode, question)
        try:
            assert ready.wait(12), case.call('status', task)
            running = case.call('agent-tasks', 'project')
            print('RUNNING', running, flush=True)
            assert running['pageCount'] == 2
            jobs = {j['task']: j for j in running['jobs']}
            assert set(jobs) == set(tasks) and all(j['state'] == 'running' for j in jobs.values())
            assert all(j['forkSource'] == 'project-agent' for j in jobs.values())
            if mode == 'cancel':
                job = jobs[tasks[0]]
                # 控制命令只中断已按任务文案和本次代次核对的第一个作业。没有任何模型审批输入。
                receipt = control.tty('agent-interrupt', job['id'], str(job['generation']), 'project')
                assert receipt['accepted'] and receipt['generation'] == job['generation']
                assert receipt['id'] == job['id']
                case.stopping = True
                time.sleep(.25)
        finally:
            release.set()
        result = case.wait(task)
        if result['state'] == 'waiting_approval':
            print('PENDING', case.call('agent-tasks', 'project'))
            assert case.call('cancel', task)['ok']
            case.wait(task, states=('cancelled',))
        assert result['state'] == 'completed' and len(replies) == 2
        states = case.call('agent-tasks', 'project')
        print('SETTLED', states)
        jobs = {j['task']: j for j in states['jobs']}
        assert len(jobs) == 2 and [j['child'] for j in replies] == [jobs[t]['id'] for t in tasks]
        assert not any('task' in row for row in case.call('agent-list')['jobs'])
        assert not work.broken and not reads.broken
        if mode in ('same', 'separate'):
            assert len(seen) == len(edits) == 2
            assert sum(row.get('status') == 'written' for row in edits.values()) == len(set(names))
            assert all(row['status'] == 'completed' for row in replies)
            for i,name in enumerate(tasks):
                effect = 'file_version_conflict' if edits[i].get('error') else None
                assert replies[i].get('effectFailure') == jobs[name].get('effectFailure') == effect
            if mode == 'same':
                assert '任务未完成' in result['text'] and '正常返回 1/2' in result['text'], result
                assert '文件版本冲突未写入 1 项' in result['text'] and '两项均已完成。' not in result['text']
            for name in set(names):
                winner = (case.work / name).read_text()
                index = tasks.index(winner)
                assert names[index] == name and edits[index]['status'] == 'written'
        else:
            expected = 'cancelled' if mode == 'cancel' else 'failed'
            first = jobs[tasks[0]]
            assert first['state'] == replies[0]['status'] == expected
            assert first['failureReason'] == ('cancelled' if mode == 'cancel' else 'model_http')
            assert replies[1]['status'] == 'completed' and jobs[tasks[1]]['state'] == 'succeeded'
            assert (case.work / names[0]).read_text() == 'start'
            assert (case.work / names[1]).read_text() == tasks[1]
            assert len(edits) == len(seen) == 1 and 1 in edits
        parent = case.read('grants.list', chat='project-agent')
        print('DELEGATION-GRANT', parent)
        assert len(parent) == 1 and parent[0]['tool'] == 'delegate_parallel' and parent[0]['allowed']
        assert json.loads(parent[0]['arguments']) == dict(tasks=tasks, tools='project')
        grants = list(parent)
        for i, task_name in enumerate(tasks):
            child = jobs[task_name]
            own = case.read('grants.list', chat=child['chat'])
            print('CHILD-GRANT', task_name, own)
            if i not in edits:
                assert not own
                continue
            assert len(own) == 1 and own[0]['tool'] == 'write_file' and own[0]['allowed']
            assert own[0]['authorization']['via'] == 'host_policy'
            assert json.loads(own[0]['arguments']) == dict(path=names[i], expected_sha256=digest('start'), text=task_name)
            assert own[0]['argsHash'] == digest(own[0]['arguments'])
            grants += own
        assert len(grants) == len({g['id'] for g in grants}) == len({g['argsHash'] for g in grants})
        assert not case.reviews
        trace = b''
        while select.select([owner.stderr], [], [], .05)[0]:
            chunk = os.read(owner.stderr.fileno(), 4096)
            if not chunk:
                break
            trace += chunk
        print('STATUS-LOG', trace.decode())
        assert b'Subagents (2) #1=running #2=running' in trace
        assert not any(name.encode() in trace for name in tasks)
        assert not case.query("SELECT id FROM agent_jobs WHERE state IN ('queued','running','waiting','cancel_requested')")
        if mode in ('cancel', 'failure'):
            assert '两项均已完成' not in result['text']
            assert '任务未完成' in result['text'] and '正常返回 1/2' in result['text'], result
            assert ('取消 1' if mode == 'cancel' else '失败或结果未知 1') in result['text']
            assert '直接文件写入 0 次' in result['text'] and '本轮直接调用成功 1 次' in result['text']
    written = sum(row.get('status') == 'written' for row in edits.values())
    print('PASS', mode, 'HTTP barrier', len(initial), 'read receipts', len(seen), 'write proposals',
          len(edits), 'written', written, 'stale refused', len(edits)-written,
          'distinct grants', len(grants), flush=True)


if __name__ == '__main__':
    assert sys.argv[3:] and set(sys.argv[3:]) <= {'separate', 'same', 'failure', 'cancel'}
    for action in sys.argv[3:]:
        with project(action) as session:
            exercise(session, action)
