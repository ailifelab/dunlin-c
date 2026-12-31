"""实签 Command 在真实副作用之后遭遇空回复、限流、断连和工具失败。"""
import json
import sys

from macos_command_product import answer, project, tool


def legacy(case):
    # 旧工具未声明时，即使模型给出完整参数，也不能成为写入授权。
    def respond(messages, tools):
        assert 'shell' in tools and not {'write_file', 'patch_file'} & tools.keys()
        if len(case.requests) == 1:
            return tool('obsolete', 'write_file', path='obsolete.txt', text='unexpected', expected_sha256='new')
        assert len(case.requests) == 2 and messages[-1]['tool_call_id'] == 'obsolete'
        print('UNAVAILABLE', messages[-1])
        return answer('旧工具没有执行。')

    case.respond = respond
    with case.owner():
        result = case.wait(case.follow('obsolete', '只核对默认工作区的旧工具可用性。'))
        rows = case.query('SELECT call_id,stage,outcome FROM tool_records ORDER BY id')
        print('RECORDS', rows)
        assert rows == [('obsolete', 'not_executed', None)]
        assert not (case.work / 'obsolete.txt').exists() and not case.read('grants.list', chat='project-agent')
        assert len(case.requests) == 2 and not case.reviews and '未执行' in result['text']
    print('PASS default workspace refuses unlisted legacy mutation without authorization or effect')


def auxiliary(case):
    goal = '仅检查授权决策，不能写入。'
    proposal = "printf '%s' /etc/hosts > reviewed.txt"

    def respond(messages, tools):
        if len(case.requests) == 1:
            return tool('plan', 'todo_write', todos=[dict(content='检查权限', status='in_progress')])
        assert len(case.requests) == 2 and messages[-1]['tool_call_id'] == 'plan'
        return tool('check', 'shell', command=proposal)

    def resolve(source):
        assert source['action']['command'] == proposal and source['user'] == goal
        return 503

    case.respond, case.resolve = respond, resolve
    with case.owner():
        job = case.follow('unavailable-review', goal)
        assert case.wait(job)['state'] == 'waiting_approval'
        assert case.call('cancel', job)['ok']
        case.wait(job, states=('cancelled',))
        assert len(case.requests) == 2 and len(case.reviews) == 1 and not list(case.work.iterdir())
    print('PASS review HTTP 503 prompts once, no retry or effect with pending checklist')


def exercise(case, failure):
    goal = '只追加一次 one 到 retry.txt，读取复核，再完成清单。'
    path = case.work / 'retry.txt'
    write = 'printf one >> retry.txt'
    steps = []

    def plan(done):
        return tool('finish' if done else 'plan', 'todo_write', todos=[
            dict(content='追加一次 one', status='completed' if done else 'in_progress'),
            dict(content='复读文件', status='completed' if done else 'pending')])

    def respond(messages, tools):
        n = len(steps)
        assert n < 8 and {'todo_write', 'shell'} <= tools.keys()
        assert any(m['content'] == goal for m in messages)
        last = next((m for m in reversed(messages) if m['role'] == 'tool'), {})
        previous = last.get('tool_call_id')
        steps.append(previous)
        print('STEP', n, previous, (last.get('content') or '')[:120], flush=True)
        if not n:
            return plan(False)
        if n == 1:
            assert previous == 'plan'
            return tool('one-write', 'shell', command=write)
        assert path.read_text() == 'one'
        if failure in ('exhausted', 'off', 'permanent'):
            assert previous == 'one-write'
            return 400 if failure == 'permanent' else 503
        if n == 2:
            assert previous == 'one-write' and last['content'].startswith('exit_code=0')
            if failure == 'tool':
                return tool('failed-read', 'shell', command='cat absent.txt')
            return dict(empty=answer(''), disconnect='disconnect', limit=429, server=503)[failure]
        if n == 3:
            if failure == 'tool':
                assert previous == 'failed-read' and json.loads(last['content'])['error'] == 'file_not_found'
            else:
                # 重试时模型再次要求执行同一写入，宿主必须识别已提交的效果。
                assert previous == 'one-write'
                return tool('duplicate', 'shell', command=write)
        if previous == 'duplicate':
            assert 'Tool not executed. This effect already has a committed receipt.' in last['content']
        if previous in ('duplicate', 'failed-read'):
            return tool('confirm', 'shell', command='cat retry.txt')
        if previous == 'confirm':
            receipt = json.loads(last['content'])
            assert receipt['output'] == 'one' and receipt['exit_code'] == 0
            assert receipt['execution'] == 'bounded_read_observation' and receipt['effectApplied'] is False
            return plan(True)
        assert previous == 'finish'
        return answer('已复读 retry.txt，确认只写入一次。')

    case.respond = respond
    with case.owner():
        job = case.follow('recover', goal)
        result = case.wait(job)
        records = case.query('SELECT call_id,stage,outcome FROM tool_records ORDER BY id')
        grants = case.read('grants.list', chat='project-agent')
        print('RECORDS', records, 'STEPS', steps, 'GRANTS', grants, flush=True)
        assert len(grants) == 1 and grants[0]['allowed'] and grants[0]['tool'] == 'shell'
        assert records[1] == ('one-write', 'committed', 'completed') and path.read_text() == 'one'
        if failure in ('exhausted', 'off', 'permanent'):
            assert result['state'] == 'failed' and len(steps) == (5 if failure == 'exhausted' else 3)
            assert len(records) == 2 and result['diagnostic']['lastHttpStatus'] == (400 if failure == 'permanent' else 503)
        else:
            assert result['state'] == 'completed' and '2/2' in result['text']
            assert len(steps) == (6 if failure == 'tool' else 7)
            assert records[-2] == ('confirm', 'committed', 'completed') and records[-1][0] == 'finish'
            if failure == 'tool':
                assert records[2][0] == 'failed-read' and records[2][2] != 'completed'
            else:
                assert records[2][:2] == ('duplicate', 'not_executed')
        assert not case.reviews
    print('PASS', failure, 'one write, one authorization, requests', len(steps), 'state', result['state'])


if __name__ == '__main__':
    assert sys.argv[3:]
    for action in sys.argv[3:]:
        if action in ('legacy', 'auxiliary'):
            with project(action) as session:
                (legacy if action == 'legacy' else auxiliary)(session)
            continue
        kind = action.split('-')[-1]
        assert kind in ('limit', 'server', 'empty', 'disconnect', 'tool', 'exhausted', 'off', 'permanent')
        policy = None if action.startswith('default-') else dict(
            mode='normal', maxRetries=2, backoff=dict(initialDelayMs=20, maxDelayMs=50, jitterRatio=0))
        if kind == 'off':
            policy = 'off'
        print('POLICY', action, policy or 'automatic')
        with project(action, retry=policy) as session:
            exercise(session, kind)
