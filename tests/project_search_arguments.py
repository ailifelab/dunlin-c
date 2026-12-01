"""Exercise search validation and compare the fixed DSH rc.3 argument parsers."""

import ctypes as C
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tarfile
import tempfile


DONE, INVALID_ARGUMENTS = 0, 8
POINTER, STRING = C.c_void_p, C.c_char_p
Check = C.CFUNCTYPE(C.c_int, POINTER, STRING, POINTER, C.POINTER(C.c_int),
                    C.POINTER(C.c_int), POINTER, C.c_size_t)
Call = C.CFUNCTYPE(C.c_int, POINTER, STRING, POINTER, POINTER, C.c_size_t,
                   C.c_uint, C.POINTER(POINTER))
DSH_COMMIT = '1f81c047fc48fa190a683e469daa699857e9afe8'
DSH_HASHES = {
    'glob': '37c85bc8f63e925cdab8c63e11e28b8420cbb4560a03efb87cf4a2a45b6dae6e',
    'grep': 'ad5dc6b5b9a41d8290172aa8d8dd7d4ddc66aa6cf6dfceba7d130666fd29a019',
}


class Tools(C.Structure):
    _fields_ = [('ctx', POINTER), ('schema', POINTER), ('check', Check), ('call', Call)]


def cases():
    rows = []
    trim = [*range(0x09, 0x0e), 0x20, 0xa0, 0x1680, *range(0x2000, 0x200b),
            0x2028, 0x2029, 0x202f, 0x205f, 0x3000, 0xfeff]
    for suffix, blank in [('empty', ''), ('mixed', ' \t\u3000\ufeff'),
                          *((f'U+{code:04X}', chr(code)) for code in trim)]:
        for tool, field in [('glob', 'pattern'), ('glob', 'path'),
                            ('grep', 'path'), ('grep', 'include')]:
            args = {'pattern': '*.txt' if tool == 'glob' else 'needle'}
            args[field] = blank
            rows.append((f'{tool}-{field}-{suffix}', tool, args, False, None))
    rows += [
        ('glob-omitted-path', 'glob', {'pattern': ' note.txt '}, True, ' note.txt '),
        ('glob-dot-path', 'glob', {'pattern': '*.txt', 'path': '.'}, True, 'root.txt'),
        ('glob-literal-path', 'glob', {'pattern': '*.txt', 'path': ' docs '}, True, ' docs /leaf.txt'),
        ('glob-NEL-path', 'glob', {'pattern': '*.txt', 'path': '\u0085'}, True, '\u0085/leaf.txt'),
        ('glob-nontrim-pattern', 'glob', {'pattern': '\u180e.txt'}, True, '\u180e.txt'),
        ('grep-empty-pattern', 'grep', {'pattern': ''}, False, None),
        ('grep-ASCII-space-regex', 'grep', {'pattern': ' ', 'path': 'root.txt'}, True, 'root.txt'),
        ('grep-Unicode-space-regex', 'grep', {'pattern': '\u3000', 'path': 'root.txt'}, True, 'root.txt'),
        ('grep-literal-path', 'grep', {'pattern': 'needle', 'path': ' docs '}, True, ' docs /leaf.txt'),
        ('grep-literal-include', 'grep', {'pattern': 'needle', 'include': ' note.txt '}, True, ' note.txt '),
        ('grep-NEL-include', 'grep', {'pattern': 'needle', 'include': '\u0085'}, True, '\u0085/\u0085'),
    ]
    return rows


def run_reference(archive, root, rows):
    # Use the parser bodies from the exact locked input and Node's type
    # stripper. These functions have no external dependencies.
    declarations = []
    with tarfile.open(archive, 'r:gz') as source:
        for tool, checksum in DSH_HASHES.items():
            member = f'deepseek-harness-{DSH_COMMIT}/packages/fs/tool-fs-search/src/{tool}.ts'
            data = source.extractfile(member).read()
            assert hashlib.sha256(data).hexdigest() == checksum, member
            names = ['parseGlobArgs'] if tool == 'glob' else ['validateInclude', 'parseGrepArgs']
            for name in names:
                match = re.search(r'^(?:export )?function ' + name + r'\(.*?^}', data.decode(),
                                  re.MULTILINE | re.DOTALL)
                assert match, name
                declarations.append(match[0])
    entry = root / 'dsh-parse.ts'
    entry.write_text("import { readFileSync } from 'node:fs';\n" + '\n'.join(declarations) + """
const rows = JSON.parse(readFileSync(0, 'utf8'));
for (const [id, tool, args] of rows) {
  let result = null;
  try {
    result = (tool === 'glob' ? parseGlobArgs : parseGrepArgs)(args);
  } catch (error) {
    if (!(error instanceof Error) || error.name !== 'Error') throw error;
  }
  console.log(JSON.stringify({ id, result }));
}
""", encoding='utf-8')
    observations = subprocess.check_output(['node', str(entry)], input=json.dumps(rows).encode())
    observed = [json.loads(line) for line in observations.splitlines()]
    assert len(observed) == len(rows)
    for row, (case_id, _, args, accepted, _) in zip(observed, rows):
        assert row == {'id': case_id, 'result': args if accepted else None}, row
    print(f'DSH rc.3 parser observations matched {len(rows)} expectations', flush=True)


def run_dunlin(sdk_path, root, rows):
    sdk = C.CDLL(str(sdk_path))
    for name, args, result in (
        ('dc_project_tools_open', [C.POINTER(Tools), STRING, STRING], C.c_int),
        ('dc_project_tools_close', [C.POINTER(Tools)], None),
        ('json_tokener_parse', [STRING], POINTER),
        ('json_object_put', [POINTER], C.c_int),
        ('dc_free', [POINTER], None),
    ):
        function = getattr(sdk, name)
        function.argtypes, function.restype = args, result

    project = root / 'project'
    for name in ('root.txt', ' note.txt ', ' docs /leaf.txt', ' /leaf.txt',
                 '\u3000/leaf.txt', '\u0085/leaf.txt', '\u0085/\u0085', '\u180e.txt'):
        path = project / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text('needle x y\u3000z\n', encoding='utf-8')

    service = Tools()
    assert sdk.dc_project_tools_open(C.byref(service), os.fsencode(project), b'ask')
    failures = []
    try:
        for case_id, tool, args, accepted, expected_path in rows:
            payload = sdk.json_tokener_parse(json.dumps(args).encode())
            assert payload, case_id
            approval, effect = C.c_int(-1), C.c_int(-1)
            error = C.create_string_buffer(256)
            output = POINTER()
            expected = DONE if accepted else INVALID_ARGUMENTS
            try:
                check = service.check(service.ctx, tool.encode(), payload, C.byref(approval),
                                      C.byref(effect), error, len(error))
                status = service.call(service.ctx, tool.encode(), payload, None, 8192, 3000,
                                      C.byref(output))
                raw = C.string_at(output).decode() if output else ''
                if check != expected or status != expected:
                    failures.append((case_id, expected, check, status))
                elif accepted:
                    assert approval.value == effect.value == 0, case_id
                    result = json.loads(raw)
                    paths = result['paths'] if tool == 'glob' else [
                        match['path'] for match in result['matches']]
                    assert expected_path in paths, (case_id, paths)
            finally:
                if output:
                    sdk.dc_free(output)
                sdk.json_object_put(payload)
    finally:
        sdk.dc_project_tools_close(C.byref(service))
    for case_id, expected, checked, called in failures:
        print(f'{case_id}: expected {expected}, check returned {checked}, call returned {called}')
    assert not failures, f'{len(failures)} of {len(rows)} argument cases disagreed'
    print(f'Dunlin check and call matched {len(rows)} search argument cases')


if __name__ == '__main__':
    sdk_path, stage = map(Path, sys.argv[1:3])
    rows = cases()
    with tempfile.TemporaryDirectory(prefix='search-arguments-', dir=stage) as directory:
        root = Path(directory)
        if len(sys.argv) == 4:
            run_reference(Path(sys.argv[3]), root, rows)
        run_dunlin(sdk_path.resolve(), root, rows)
