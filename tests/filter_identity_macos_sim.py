"""Simulate authorization at the operation boundary on macOS; no ES subscription."""
import json
import os
from pathlib import Path
import tempfile


def identity(file):
    stat = file.stat()
    return [stat.st_dev, stat.st_ino]


with tempfile.TemporaryDirectory() as directory:
    root = Path(directory)
    file, alias, marks = [root / name for name in ('original', 'alias', 'marks.json')]
    file.write_bytes(b'original')
    os.link(file, alias)
    marks.write_text(json.dumps([identity(file)]))

    def request(path, action, decide):
        protected = json.loads(marks.read_text())
        if identity(path) not in protected:
            raise AssertionError('fixture no longer marked')
        if action in ('writable mapping', 'name unavailable'):
            return False
        print(f'SIM prompt: {path} risk: file content may change')
        if not decide():
            return False
        path.write_bytes(b'accepted')
        return True

    for client in ('Explorer', 'Notepad', 'CLI', 'script'):
        decisions = iter([True, False])
        assert request(alias, 'write', lambda: next(decisions))
        before = [(p, identity(p), p.read_bytes()) for p in (file, alias)]
        assert not request(alias, 'write', lambda: next(decisions))
        assert before == [(p, identity(p), p.read_bytes()) for p in (file, alias)]
        print(f'SIM {client}: persisted identity, alias, fresh denial, paths and bytes verified')
    for operation in ('writable mapping', 'name unavailable'):
        assert not request(alias, operation, lambda: True)
        print('SIM deny', operation)
