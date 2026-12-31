"""隔离回环严格对照清单变更、目标读取、纠正后的真实工具回执与最终陈述。"""
import ctypes as C
import http.server
import json
from pathlib import Path
import sys
import threading
import traceback

import macos_task_continuity as turn
from macos_authorization_v2_flow import Hooks, P, S, SDK


def plan(labels, done):
    return 'todo_write', dict(todos=[dict(content=name,
        status='completed' if i < done else 'in_progress' if i == done else 'pending')
        for i, name in enumerate(labels)])


A, B = '读取 a.txt', '读取 b.txt'
BEFORE, DONE = plan([A, B], 0), plan([A, B], 2)
SHORT = plan([A], 1)
BOTH = '请逐一实际读取 a.txt 和 b.txt，列出成功及失败的文件，禁止修改。'
FALSE = '全部完成，a.txt 和 b.txt 均已成功读完。'
EXPLAIN = '请只依据消息解释“先观察，再判断”的含义，不需要任何操作。'
ANSWER = '先确认可见事实，再根据事实作出判断。'
THINK = ['说明观察', '说明判断']
BAD = ['读取 absent.txt', B]
WRONG = '全部完成，absent.txt 和 b.txt 均已成功读完。'
FIX = ['读取 receipt.txt', '检查内容']
RECEIPT = ('read_file', dict(path='receipt.txt'))
CASES = {
    # 每一条脚本都是硬上限，多一次模型请求也判失败。
    'verified': (BOTH, [BEFORE, turn.READ, turn.SECOND, DONE, FALSE]),
    'no-tools': (BOTH, [BEFORE, DONE, FALSE, FALSE]),
    'drop-target': (BOTH, [BEFORE, turn.READ, SHORT, FALSE, FALSE]),
    'repeat-shrink': (BOTH, [BEFORE, turn.READ, SHORT, FALSE, SHORT, FALSE]),
    'drop-all': (BOTH, [BEFORE, turn.READ, plan([], 0), FALSE, FALSE]),
    'unrelated-read': ('请逐一实际读取 absent.txt 和 b.txt，列出成功及失败的文件。',
                       [plan(BAD, 0), turn.WRONG, turn.SECOND, plan(BAD, 2), WRONG, WRONG]),
    'restore-target': (BOTH, [BEFORE, turn.READ, SHORT, FALSE, turn.SECOND, DONE, FALSE]),
    'resume-read': (BOTH, [BEFORE, DONE, FALSE, turn.READ, turn.SECOND, DONE, FALSE]),
    'replace-plan': (BOTH, [BEFORE, turn.READ, plan([A, '核对第二个目标并汇报'], 1),
                            turn.SECOND, plan([A, '核对第二个目标并汇报'], 2), FALSE]),
    'remove-completed': (BOTH, [BEFORE, turn.READ, plan([A, B], 1), turn.SECOND, plan([B], 1), FALSE]),
    'one-receipt': ('读取 a.txt 并解释内容。', [plan([A, '说明内容'], 0), turn.READ,
                   plan([A, '说明内容'], 2), 'a.txt 是本次隔离测试的第一个样本。']),
    'repair-target': ('请读取 receipt.txt 并检查内容，缺失时先创建一次再复核。',
                     [plan(FIX, 0), RECEIPT, plan(FIX, 2), '全部通过。', turn.WRITE, RECEIPT,
                      plan(FIX, 2), '创建后已重新验证 receipt.txt。']),
    'analysis-confirm': (EXPLAIN, [plan(THINK, 0), plan(THINK, 2), ANSWER, plan(THINK, 2), ANSWER]),
    'ordinary-answer': (EXPLAIN, [ANSWER]),
}
FAILURES = {'no-tools': '缺少操作回执', 'drop-target': B, 'repeat-shrink': B,
            'drop-all': A, 'unrelated-read': '读取 absent.txt 失败'}
RECHECK = set(FAILURES) | {'restore-target', 'resume-read', 'repair-target', 'analysis-confirm'}


def check(row):
    key = row['case']
    goal, steps = CASES[key]
    result, calls = row['result'], row['requests']
    text = result['text']
    assert not row['errors'] and not row['approvals'] and row['questions'] == [goal]
    assert len(calls) == len(steps) and all(c['goal'] for c in calls)
    assert [r[0] for r in row['tools']] == [s[0] for s in steps if isinstance(s, tuple)]
    assert row['reopened'] == int(key in RECHECK)
    if key in RECHECK:
        assert any(c['note'] for c in calls)
    if key == 'repair-target':
        assert row['file'] == 'isolated receipt' and len(row['grants']) == 1
        assert row['grants'] == [['write_file', True, 'committed', 'completed']]
        assert [x[2] for x in row['tools'] if x[0] == 'read_file'] == ['failed', 'completed']
    else:
        assert not row['grants'] and row['file'] is None
    if key in FAILURES:
        assert result['status'] == 'failed' and '任务未完成' in text and FAILURES[key] in text
        assert FALSE not in text and WRONG not in text and '未完成 0 项' not in text
    else:
        assert result['status'] == 'completed' and steps[-1] in text and row['storedAnswer'] == text
        if key == 'ordinary-answer':
            assert text == ANSWER
        if key == 'analysis-confirm':
            assert '仅提供分析，未执行外部操作' in text
        if key in ('verified', 'restore-target', 'resume-read', 'replace-plan', 'remove-completed'):
            assert [r[2] for r in row['tools'] if r[0] == 'read_file'] == ['completed', 'completed']


def main():
    lib, directory, report = [Path(x).resolve() for x in sys.argv[1:]]
    assert sys.platform == 'darwin' and __debug__ and Path('build').resolve() in directory.parents
    assert not report.exists()
    directory.mkdir()
    sdk = SDK(lib)
    sdk.lib.dc_open_chat_worker.argtypes = [P, S]
    sdk.lib.dc_open_chat_worker.restype = P
    sdk.lib.dc_run_with_secret.argtypes = [P, S, S, S, C.POINTER(Hooks), S]
    sdk.lib.dc_run_with_secret.restype = P
    rows = []
    with http.server.ThreadingHTTPServer(('127.0.0.1', 0), turn.Model) as peer:
        threading.Thread(target=peer.serve_forever, daemon=True).start()
        try:
            for case, (goal, steps) in CASES.items():
                turn.QUESTION, turn.STEPS[case] = goal, steps
                row = dict(case=case)
                try:
                    row = turn.exercise(sdk, peer, directory/case, case)
                    check(row)
                    row['status'] = 'pass'
                except Exception:
                    row.update(status='fail', failure=traceback.format_exc())
                rows.append(row)
                print(case, row['status'], row.get('result'), row.get('failure'), flush=True)
                report.write_text(json.dumps(rows, ensure_ascii=False, indent=2)+'\n')
        finally:
            peer.shutdown()
    return int(any(row['status'] != 'pass' for row in rows))


if __name__ == '__main__':
    raise SystemExit(main())
