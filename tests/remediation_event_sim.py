"""Simulated macOS authorization events using harmless real remediation fixtures."""
from pathlib import Path
import io
import re
import runpy
import tempfile

remediate = runpy.run_path(str(Path(__file__).resolve().parents[1] / 'scripts/remediate-file.py'))['remediate']


class Dialog(io.StringIO):
    def __init__(self, answer):
        super().__init__()
        self.answer = answer

    def readline(self):
        self.challenge = re.search(r'输入 ([0-9a-f]{8})', self.getvalue())[1]
        return self.challenge if self.answer == 'current' else self.answer


with tempfile.TemporaryDirectory() as folder:
    target = Path(folder).resolve() / 'marked-fixture.txt'
    replacement = target.with_name('replacement.txt')
    replacement.write_bytes(b'clean')
    for origin in ('CLI', 'desktop', 'external-script'):
        for operation, source in [('replace', replacement), ('delete', None)]:
            target.write_bytes(b'harmless marked sample')
            old = Dialog('decline')
            assert not remediate(target, source, old)
            assert target.read_bytes() == b'harmless marked sample'
            assert ascii(str(target)) in old.getvalue() and '风险' in old.getvalue()
            replay = Dialog(old.challenge)
            assert not remediate(target, source, replay)
            assert target.read_bytes() == b'harmless marked sample'
            assert remediate(target, source, Dialog('current'))
            assert (target.read_bytes() == b'clean') if source else not target.exists()
            print('SIMULATION', origin, operation, 'path/risk shown; deny and replay preserved original; fresh consent applied')
