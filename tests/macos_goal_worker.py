"""macOS 前台 Goal 的真实工作连接、单次权限控制器和持久化回归。"""
import argparse
from contextlib import closing, contextmanager
import ctypes as C
import json
import os
from pathlib import Path
import tempfile
from threading import Thread

from desktop_fixture_sqlite import isolated_sqlite
from desktop_goal import ref
from desktop_goal_round import RoundPeer
from desktop_live_goal_permissions import P, S, api
from desktop_plan_review import APPROVE, CANCEL, EVENT, Hooks, ModelServer
from desktop_skill_draft_management import SDK, wire


def exercise(sdk, root, peer, baseline):
    lib = sdk.lib
    common = (P, S, S, S, C.c_int64, P, S, P)
    original = api(sdk, 'dc_goal_continue_with_live_permissions', P, *common, P)
    ordinary = api(sdk, 'dc_goal_continue_with_knowledge', P, *common)
    open_control = api(sdk, 'dc_live_permissions_open', P)
    if not baseline:
        live = api(sdk, 'dc_chat_worker_continue_goal_with_live_permissions', P, *common, P)
        bound = api(sdk, 'dc_live_permissions_open_for_chat', P, S, S)
    close_control = api(sdk, 'dc_live_permissions_close', None, P)
    mode = api(sdk, 'dc_live_permissions_get', S, P)
    set_mode = api(sdk, 'dc_live_permissions_set', C.c_int, P, S)
    open_worker = api(sdk, 'dc_open_chat_worker', P, P, S)
    open_agent = api(sdk, 'dc_open_agent_worker', P, P)
    handoff = api(sdk, 'dc_chat_worker_handoff_goal', C.c_int, P, P)
    next_goal = api(sdk, 'dc_goal_next', P, P, S, C.POINTER(C.c_int64))
    send = api(sdk, 'dc_run_message_with_live_permissions', P, P, S, S, S, P, S, S, P, P, S, P, P)
    state, work = root / 'state', root / 'work'
    state.mkdir(mode=0o700)
    work.mkdir(mode=0o700)
    cfg = wire(dict(base_url='http://127.0.0.1:%d/v1' % peer.server_port, model='owned',
                    protocol='chat', stream=False, desktop_tools='ask'))
    events, approvals, runs, rounds = [], [], [], []
    control = None
    stopped = stop_at_commit = False

    @EVENT
    def event(_, name, data):
        nonlocal stopped
        if name == b'permissions.live':
            events.append(mode(control))
        if name == b'chat.commit':
            events.append(data)
            if stop_at_commit:
                stopped = True
        if name == b'tool.post_execute':
            approvals.append(name)

    hooks = Hooks(None, event, APPROVE(lambda _, name, args: approvals.append(name) or 0),
                  CANCEL(lambda _: int(stopped)))

    @contextmanager
    def connection(handle):
        assert handle
        try:
            yield handle
        finally:
            lib.dc_close(handle)

    @contextmanager
    def permissions(chat=None, directory=state):
        nonlocal control
        control = bound(os.fsencode(directory), chat.encode()) if chat and not baseline else open_control()
        assert control
        try:
            assert mode(control) is None
            yield control
            assert mode(control) is None and not set_mode(control, b'request')
        finally:
            close_control(control)
            control = None

    def next_ref(chat):
        revision = C.c_int64()
        raw = next_goal(owner, chat.encode(), C.byref(revision))
        if raw:
            try:
                return dict(id=C.string_at(raw).decode(), revision=revision.value)
            finally:
                lib.dc_free(raw)

    def snapshot(chat):
        return (sdk.get(owner, 'goal.get', chat=chat), next_ref(chat),
                sdk.get(owner, 'goal.rounds', chat=chat), sdk.take(lib.dc_messages(owner, chat.encode())))

    def args(handle, chat, goal):
        return (handle, chat.encode(), cfg, goal['id'].encode(), goal['revision'], C.byref(hooks), b'', None)

    def reject(fn, params, ctrl, error=None):
        chat = params[1].decode()
        before = snapshot(chat), peer.calls, list(events)
        raw = fn(*params, ctrl)
        reply = sdk.take(raw) if raw else None
        expected = None if not error else dict(status='cancelled' if stopped else 'busy', error=error)
        assert reply == expected, (chat, reply, expected)
        assert (snapshot(chat), peer.calls, events) == before, chat

    def check(chat, reply, previous_calls, goal=None, number=1, controlled=True, cancelled=False):
        status = 'cancelled' if cancelled else 'completed'
        assert reply['status'] == status, reply
        assert peer.calls == previous_calls + int(not cancelled)
        if controlled:
            assert events[0] == b'request' and events[-1] is None, events
        commits = [json.loads(row) for row in (events[1:-1] if controlled else events)]
        events.clear()
        run = commits[0]['run']
        assert run and run not in {row[0] for row in runs}
        # through 是整个聊天的持久序号，第二轮须接续首轮的两条消息。
        offset = 2 * (number - 1)
        assert [(row['chat'], row['run'], row['through'], row['settlesModel']) for row in commits] == [
            (chat, run, offset + index, bool(index)) for index in range(1 if cancelled else 2)], commits
        runs.append((run, chat, status))
        current, offered, history, messages = snapshot(chat)
        assert len(messages) == 2 * number - int(cancelled), messages
        assert [row['role'] for row in messages] == (['user', 'assistant'] * number)[:len(messages)]
        if not cancelled:
            assert reply['text'] == messages[-1]['content'] == 'Owned fixture final'
        assert sdk.get(owner, 'permissions.get', chat=chat)['mode'] == 'request'
        if goal is None:
            assert current is offered is None and not history and messages[0]['content'] == 'plain topic'
            return
        for i, row in enumerate(messages[::2], 1):
            assert row['content'].startswith('Continue the existing goal in round %d of 2.' % i)
            assert row['content'].endswith('\n\n' + goal['objective'])
        reason = 'cancelled' if cancelled else ('continue' if number == 1 else 'round_budget')
        rounds.append((run, chat, goal['id'], goal['revision'], number, status, reason))
        assert [(r['run'], chat, r['goalId'], r['revision'], r['round'], r['status'], r['reason'])
                for r in history] == [r for r in reversed(rounds) if r[1] == chat], history
        assert current['id'] == goal['id'] and current['roundsStarted'] == number
        assert current['phase'] == ('paused' if cancelled else 'active' if number == 1 else 'blocked')
        assert current['activation'] == ('armed' if reason == 'continue' else 'disarmed')
        assert offered == (ref(goal) if reason == 'continue' else None), (current, offered)

    with connection(lib.dc_open(os.fsencode(state))) as owner:
        goals = {}
        for chat in ('plain', 'current', 'other', 'cancel', 'compat', 'owner'):
            assert lib.dc_add_chat(owner, chat.encode(), chat.encode(), os.fsencode(work))
            if chat != 'plain':
                goals[chat] = sdk.get(owner, 'goal.create', chat=chat, objective='Owned ' + chat, maxGoalRounds=2)
        stale = goals['current']
        current = sdk.get(owner, 'goal.edit', chat='current', **ref(stale), objective='Current revision only')
        assert current['revision'] > stale['revision'] and next_ref('current') == ref(current)
        with permissions('plain') as ctrl, connection(open_worker(owner, b'plain')) as worker:
            accepted = C.c_int()
            reply = sdk.take(send(worker, b'plain', cfg, b'plain topic', C.byref(hooks), b'', None,
                                  C.byref(accepted), None, None, None, ctrl))
            assert accepted.value == 1 and handoff(owner, worker)
            check('plain', reply, 0)
        if not baseline:
            with permissions('plain') as ctrl, connection(open_worker(owner, b'plain')) as worker:
                reject(live, args(worker, 'plain', current), ctrl, 'goal_disarmed')
        print('PASS plain topic accepted once, no Goal, no implicit continuation')

        with connection(open_worker(owner, b'current')) as worker:
            params = args(worker, 'current', current)
            with permissions('current') as ctrl:
                reject(original, params, ctrl)
            print('REPRO original API + matching worker + live control -> NULL, zero requests/commits/rounds')
            if not baseline:
                with permissions('current') as ctrl, connection(open_agent(owner)) as agent:
                    for handle in (owner, agent):
                        for value in (ctrl, None):
                            reject(live, args(handle, 'current', current), value)
                with permissions('other') as ctrl:
                    reject(live, params, ctrl)
                    for value in (ctrl, None):
                        reject(live, args(worker, 'other', goals['other']), value)
                # 聊天同名也不能借用另一身份目录的控制器。
                alternate = root / 'alternate'
                alternate.mkdir(mode=0o700)
                with connection(lib.dc_open(os.fsencode(alternate))) as other:
                    assert lib.dc_add_chat(other, b'current', b'current', os.fsencode(work))
                with permissions('current', alternate) as ctrl:
                    reject(live, params, ctrl)
                print('PASS owner, agent, cross-chat worker, wrong chat and wrong directory rejected')
        # 原入口的主连接是正对照。基线只在此路径检查陈旧修订，修复后直接检查工作连接。
        with permissions() as ctrl:
            before = peer.calls
            reply = sdk.take(original(*args(owner, 'owner', goals['owner']), ctrl))
            check('owner', reply, before, goals['owner'])
        proceed = original if baseline else live
        with connection(open_worker(owner, b'current')) as worker:
            target = owner if baseline else worker
            for wrong in (stale, dict(current, id=goals['other']['id'])):
                with permissions('current') as ctrl:
                    reject(proceed, args(target, 'current', wrong), ctrl, 'goal_stale_revision')
                    reject(proceed, args(target, 'current', current), ctrl)
        print('PASS real stale revision, wrong ID and reuse after refusal have no effect')

        # 每一轮都从主连接重新取得资格，另开工作连接，避免同一连接掩盖交接失败。
        for chat in ('current', 'other', 'compat'):
            if baseline and chat == 'compat':
                continue
            goal = current if chat == 'current' else goals[chat]
            for number in range(1, 3):
                assert next_ref(chat) == ref(goal)
                before = peer.calls
                controlled = not baseline and chat != 'other'
                with connection(open_worker(owner, chat.encode())) as worker:
                    params = args(worker, chat, goal)
                    if controlled:
                        with permissions(chat if chat == 'current' else None) as ctrl:
                            reply = sdk.take(proceed(*params, ctrl))
                            reject(proceed, params, ctrl)
                    else:
                        reply = sdk.take(proceed(*params, None) if number == 1 else ordinary(*params))
                    assert handoff(owner, worker)
                check(chat, reply, before, goal, number, controlled)
            with connection(open_worker(owner, chat.encode())) as worker:
                reject(proceed, args(worker, chat, goal), None, 'goal_disarmed')
            kind = ('bound' if chat == 'current' else 'unbound') if controlled else 'null/ordinary'
            print('PASS', chat, kind, 'two separate rounds, then budget stop')

        goal = goals['cancel']
        before = peer.calls
        with connection(open_worker(owner, b'cancel')) as worker, permissions('cancel') as ctrl:
            params = args(worker, 'cancel', goal)
            stopped = True
            reject(proceed, params, None if baseline else ctrl, 'goal_cancelled')
            stopped = False
            if not baseline:
                reject(proceed, params, ctrl)
        with connection(open_worker(owner, b'cancel')) as worker, permissions('cancel') as ctrl:
            stop_at_commit = True
            reply = sdk.take(proceed(*args(worker, 'cancel', goal), None if baseline else ctrl))
            stopped = stop_at_commit = False
            if not baseline:
                reject(proceed, args(worker, 'cancel', goal), ctrl)
        check('cancel', reply, before, goal, controlled=not baseline, cancelled=True)
        with connection(open_worker(owner, b'cancel')) as worker:
            reject(proceed, args(worker, 'cancel', goal), None, 'goal_disarmed')
        print('PASS pre-cancel wrote nothing, post-commit cancel paused after one input with no replay')
        messages = sum(len(snapshot(chat)[3]) for chat in ['plain', *goals])
        assert messages == 2 * peer.calls + 1
        assert len(runs) == peer.calls + 1 and len(rounds) == peer.calls

    # 所有原生写者已关闭，独立只读核对每个提交对应的运行和目标轮次。
    with closing(isolated_sqlite.connect((state / 'conversations.sqlite').as_uri() + '?mode=ro', uri=True)) as db:
        assert sorted(db.execute('SELECT id,chat,status FROM run_records')) == sorted(runs)
        saved = db.execute('SELECT run,chat,goal,revision,round,status,reason,source_count FROM chat_goal_rounds')
        assert sorted(saved) == sorted(row + (2 * row[4] - 1,) for row in rounds)
    assert not approvals and not list(work.iterdir()) and not events
    print('PASS requests=%d messages=%d runs=%d goalRounds=%d approvals=0 toolWrites=0' %
          (peer.calls, messages, len(runs), len(rounds)))


if __name__ == '__main__':
    if not __debug__:
        raise SystemExit('请启用 Python 断言运行此测试')
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('library')
    parser.add_argument('--baseline', action='store_true', help='只使用原接口复现 worker 非空控制器被拒绝')
    options = parser.parse_args()
    with tempfile.TemporaryDirectory() as directory, ModelServer(('127.0.0.1', 0), RoundPeer) as server:
        server.proposal, server.fail, server.calls = None, False, 0
        thread = Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            exercise(SDK(options.library), Path(directory).resolve(), server, options.baseline)
        finally:
            server.shutdown()
            thread.join()
