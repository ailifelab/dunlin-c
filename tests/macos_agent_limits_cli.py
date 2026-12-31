"""实际 Command 的身份级委派设置、隐私和重新打开校验。"""
from pathlib import Path
import sys
import tempfile
from cli_desktop_collab import Store, isolate

if sys.platform != 'darwin' or not __debug__:
    raise SystemExit('需要 macOS 且必须启用断言')
with tempfile.TemporaryDirectory(prefix='agent-limit-cli-') as name:
    root = Path(name)
    isolate(root)
    store = Store(root, 1)
    original = dict(concurrency=2, maxChildren=8, timeoutSeconds=300)
    assert store.call('agent-limits')['limits'] == original
    store.call('agent-set-limits', '4', '6', '120', code=64)
    store.tty('agent-set-limits', '4', '6', '120', answer=b'n\n', code=1)
    assert store.call('agent-limits')['limits'] == original
    limited = dict(concurrency=4, maxChildren=6, timeoutSeconds=120)
    assert store.tty('agent-set-limits', '4', '6', '120')['limits'] == limited
    assert store.call('agent-limits')['limits'] == limited
    store.enqueue('agent-create', 'root', 'project', 'm', body='核对两份接口')
    store.enqueue('agent-create', 'left', 'project', 'm', 'root', body='读取左侧文件')
    store.enqueue('agent-create', 'right', 'project', 'm', 'root', body='读取右侧文件')
    store.tty('agent-cancel', 'left')
    assert all('task' not in row for row in store.call('agent-list')['jobs'])
    rows = store.call('agent-tasks', 'project')
    assert rows['pageCount'] == 3
    children = {row['id']:row for row in rows['jobs'] if row['parent'] == 'root'}
    assert children['left']['task'] == '读取左侧文件'
    assert children['left']['state'] == 'cancelled' and children['left']['failureReason'] == 'cancelled'
    assert children['right']['task'] == '读取右侧文件' and children['right']['state'] == 'queued'
    assert store.call('agent-tasks', 'other')['pageCount'] == 0
    print('PASS Command: terminal confirmation and refusal, persisted limits=4/6/120, child tasks, cancellation reason and project isolation')
