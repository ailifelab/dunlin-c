"""仅使用隔离 Unix 服务，模拟前台领取和结束，不运行模型或工具。"""
from pathlib import Path
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent / 'q21-journal'))
from checks import Library

lib = Library(sys.argv[1])
prompt = 'PRIVATE-MARK' + '长' * (16384 - len('PRIVATE-MARK'))
with tempfile.TemporaryDirectory() as base:
    root = Path(base)
    with lib.owner(root) as s:
        task = s.follow('large', prompt=prompt)['id']
        assert s.follow('large', prompt=prompt)['id'] == task
        s.follow('large', 'request_id_conflict', prompt=prompt[:-1]+'异')
        s.follow('new', 'native_task_already_active')
        work = s.take(task)
        assert work['prompt'] == prompt and work['tools'] == 'none'
        assert s.follow('large', prompt=prompt)['state'] == 'running'
        cancel = s.cmd('cancel', task_id=task)
        assert cancel['cancel_requested'] and cancel['state'] == 'running'
        assert not lib.take(s.h)
        s.finish(task, 'cancelled')
        assert s.find('large')['native_recovery_required']
        print('PASS 16384 codepoints, final-character conflict, busy, one take, in-flight cancellation')
        old = s.complete('old')
        for n in range(132):
            s.complete('filler-'+str(n))
    with lib.owner(root) as s:
        assert s.find('old')['id'] == old == s.follow('old')['id']
        assert s.find('large')['id'] == task == s.follow('large', prompt=prompt)['id']
        assert s.find('large')['state'] == 'cancelled'
        s.follow('large', 'request_id_conflict', prompt=prompt[:-1]+'异')
        assert not lib.take(s.h)
        print('PASS after reopen + 132 newer completions both IDs resolve, no tool or work redelivery')
