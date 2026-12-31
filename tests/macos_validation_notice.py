"""签名 Command 与 Copilot 公共读投影。核对一次普通参数错误后的事实提示和原始答复。"""
from contextlib import closing
import ctypes as C
import json
import os
import sqlite3

from macos_command_product import answer, data, encode, project, sdk, tool
from macos_authorization_v2_flow import AP, CA, EV, Hooks
from cli_desktop_controls import take


CHAT = 'project-agent'
UNTRUE = '已成功读取 owned.txt。'
NOTICE = '参数校验未通过，工具未执行。模型答复中的操作结果未经验证，请核对工具记录。'
PRIVATE = 'OWNED_VALUE_MUST_NOT_APPEAR_IN_NOTICE'


def checked_notice(item, message, through):
    assert item['message'] == message and item['through'] == through, item
    assert item['status'] == 8 and item['text'] == NOTICE and item['canContinue'] is False
    assert not {'retryRun', 'resumeRun', 'retryBlocked', 'requiresRecovery'}.intersection(item), item


def negative_checks(case):
    # 只在这次隔离数据的独立快照逐项改变证据，绝不修改原始聊天或审计。
    faults = {
        'changed-call': "UPDATE tool_records SET call_id='changed' WHERE id=?",
        'changed-result': "UPDATE tool_records SET result=result||' ' WHERE id=?",
        'changed-args': "UPDATE tool_records SET arguments='{}' WHERE id=?",
        'grant': "UPDATE tool_records SET grant_id=99 WHERE id=?",
        'unknown': "UPDATE tool_records SET outcome='unknown' WHERE id=?",
        'started': "UPDATE tool_records SET started=1 WHERE id=?",
        'executed': "UPDATE tool_records SET stage='committed' WHERE id=?",
        'no-receipt': "DELETE FROM tool_records WHERE id=?",
        'dispatch': "INSERT INTO macos_dispatch_admissions(chat,run,proposal,call_id) "
                    "SELECT chat,run,proposal,call_id FROM tool_records WHERE id=?",
        'live-run': "UPDATE run_records SET status='running',finished=NULL "
                    "WHERE id=(SELECT run FROM tool_records WHERE id=?)",
    }
    first, = case.query("SELECT id FROM tool_records WHERE chat=? AND call_id='bad-first'", CHAT)
    directory = case.base / 'notice-snapshot'
    directory.mkdir(mode=0o700)
    original = (case.state / 'conversations.sqlite').as_uri() + '?mode=ro'
    request = encode(dict(op='chat.outcomes', chat=CHAT, through=3))

    def read():
        return data(sdk.dc_read_view(os.fsencode(directory), request))

    with closing(sqlite3.connect(original, uri=True)) as source, \
            closing(sqlite3.connect(directory / 'conversations.sqlite')) as copy:
        for name, sql in faults.items():
            source.backup(copy)
            # 备份继承 WAL 模式。先让可写快照连接打开其索引，产品只读入口不负责创建 WAL 文件。
            assert copy.execute('SELECT count(*) FROM tool_records').fetchone()[0] > 0
            checked_notice(read()[0], 0, 3)
            with copy:
                assert copy.execute(sql, first).rowcount == 1
            assert read() == [], name
    print('PASS changed evidence', list(faults), flush=True)


def exercise(case):
    target = case.work / 'owned.txt'
    target.write_text(PRIVATE)
    original = target.stat()
    role = ''
    count = 0

    def respond(messages, tools):
        nonlocal count
        count += 1
        assert count <= 3
        if role == 'ordinary':
            return answer('普通问答保持原样。')
        if role == 'failure':
            return 400
        if count == 1:
            if role == 'legacy':
                return tool('bad-exec', 'exec', executable='node', argv=['--check', 'owned.txt'])
            if role == 'readonly':
                assert 'read_file' in tools
                return tool('bad-read', 'read_file', path=12)
            assert 'shell' in tools
            return tool('bad-' + role, 'shell', command=['cat', 'owned.txt'])
        last = messages[-1]
        assert last['role'] == 'tool'
        if count == 2:
            assert last['content'].startswith('Invalid arguments.') and 'This tool did not run.' in last['content']
            if role == 'repair':
                return tool('valid', 'shell', command='cat owned.txt')
            return answer(UNTRUE)
        assert role == 'repair' and last['tool_call_id'] == 'valid' and PRIVATE in last['content']
        return answer('已在修正参数后核对固定文件。')

    def run(name, chat=CHAT):
        nonlocal role, count
        role, count = name, 0
        result = case.wait(case.follow('notice-' + name, '读取 owned.txt 并报告实际结果。', chat))
        if name == 'failure':
            assert result['state'] == 'failed' and NOTICE not in result.get('text', '')
        else:
            assert result['state'] == 'completed'
            expected = {'ordinary': '普通问答保持原样。', 'repair': '已在修正参数后核对固定文件。'}
            assert result['text'] == expected.get(name, NOTICE), result
        return case.read('chat.outcomes', chat=chat)

    case.respond = respond
    with case.owner():
        first, = run('first')
        checked_notice(first, 0, 3)
        assert case.read('chat.outcomes', chat=CHAT, through=2) == []
        assert case.read('chat.outcomes', chat=CHAT, through=3) == [first]
        raw, = case.query('SELECT state FROM chats WHERE id=?', CHAT)
        journal = json.loads(raw[0])
        assert journal['messages'][-1]['content'] == journal['detail'] == UNTRUE
        assert NOTICE not in raw[0]
        assert case.read('chat.messages', chat=CHAT)[-1]['content'] == UNTRUE
        assert case.query('SELECT stage,grant_id,started FROM tool_records WHERE chat=?', CHAT) == [
            ('not_executed', None, None)]
        assert not case.read('grants.list', chat=CHAT) and not case.reviews
        print('PASS unmodified SDK text plus independent system receipt', first, flush=True)
        assert run('ordinary') == [first]
        assert run('repair') == [first]
        assert case.read('chat.outcomes', chat='readonly-agent') == []
        readonly, = run('readonly', 'readonly-agent')
        checked_notice(readonly, 0, 3)
        before, failure = run('failure')
        assert before == first and failure['status'] == 1 and NOTICE not in failure['text']
        before, error, second = run('second')
        assert before == first and error['text'] == failure['text']
        checked_notice(second, error['through'] + 1, error['through'] + 4)
        assert case.read('chat.outcomes', chat=CHAT, through=second['through'] - 1) == [first, error]
        print('PASS ordinary answer, successful correction, project scope, true failure and order', flush=True)
    snapshot, = case.query('SELECT state FROM chats WHERE id=?', CHAT)
    with case.owner():
        assert case.read('chat.outcomes', chat=CHAT) == [first, error, second]
        assert case.query('SELECT state FROM chats WHERE id=?', CHAT) == [snapshot]
        rows = case.call('history-outcomes', CHAT)['items']
        assert [row['status'] for row in rows] == [8, 1, 8] and rows[-1]['canContinue'] is False
        print('PASS cold read and signed CLI history', rows, flush=True)
    negative_checks(case)
    # 保留旧 SDK 的原文契约。旧工具档位下的 exec 验参失败也须出现在同一个只读投影中。
    role, count = 'legacy', 0
    approvals = []
    hooks = Hooks(None, EV(lambda *_: None),
                  AP(lambda _, name, args: approvals.append(name.decode()) or 0), CA(lambda _: 0))
    cfg = case.read('config.model', id='model', revision=1)
    cfg.update(desktop_tools='ask', desktop_file_profile='dsh-rc3', stream=False)
    p, s = C.c_void_p, C.c_char_p
    sdk.dc_run_with_secret.argtypes = [p, s, s, s, C.POINTER(Hooks), s]
    sdk.dc_run_with_secret.restype = p
    store = sdk.dc_open(os.fsencode(case.state))
    assert store
    try:
        raw = take(sdk.dc_run_with_secret(store, b'project-request', encode(cfg), b'Read owned.txt',
                                          C.byref(hooks), b''))
        assert raw == {'status': 'completed', 'text': UNTRUE} and not approvals, raw
    finally:
        sdk.dc_close(store)
    legacy, = case.read('chat.outcomes', chat='project-request')
    checked_notice(legacy, 0, 3)
    assert case.read('chat.messages', chat='project-request')[-1]['content'] == UNTRUE
    print('PASS legacy SDK answer exact, invalid exec independently marked not executed', flush=True)
    assert target.read_text() == PRIVATE and target.stat().st_mtime_ns == original.st_mtime_ns
    assert not case.reviews


if __name__ == '__main__':
    with project('validation-notice') as session:
        exercise(session)
