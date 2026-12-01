"""Compare current C project file contracts with pinned DSH fixture observations."""
import ctypes as C
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

P, S = C.c_void_p, C.c_char_p
ROOT = Path(__file__).resolve().parent
fixtures_path = ROOT / 'fixtures/dsh-file-contract.json'
fixtures = json.loads(fixtures_path.read_text(encoding='utf-8'))
sdk_path, prefix, scratch = (Path(arg).resolve() for arg in sys.argv[1:4])
reference = Path(sys.argv[4]).resolve() if len(sys.argv) > 4 else None
sdk = C.CDLL(str(sdk_path))
Check = C.CFUNCTYPE(C.c_int, P, S, P, C.POINTER(C.c_int), C.POINTER(C.c_int), P, C.c_size_t)
Call = C.CFUNCTYPE(C.c_int, P, S, P, P, C.c_size_t, C.c_uint, C.POINTER(P))


class Tools(C.Structure):
    _fields_ = [('ctx', P), ('schema', P), ('check', Check), ('call', Call)]


for name, args, result in (
    ('dc_project_tools_open', [C.POINTER(Tools), S, S], C.c_int),
    ('dc_project_tools_close', [C.POINTER(Tools)], None),
    ('dc_project_tools_enable_dsh_mutations', [C.POINTER(Tools)], None),
    ('json_tokener_parse', [S], P), ('json_object_put', [P], C.c_int), ('dc_free', [P], None),
):
    function = getattr(sdk, name)
    function.argtypes, function.restype = args, result

enable_sampling = getattr(sdk, 'dc_project_tools_enable_dsh_glob_sampling', None)
if enable_sampling:
    enable_sampling.argtypes, enable_sampling.restype = [C.POINTER(Tools)], None


def seed(root):
    root.mkdir()
    (root / 'brief.txt').write_bytes('first\r\n\r\n最后'.encode())
    # A 4-byte character crosses the C chunk boundary. The 201st line also
    # pushes the file over 1 MiB before the selected two-line window.
    (root / 'long.txt').write_bytes(b'x' * 16383 + '😀\n'.encode() +
                                   (b'y' * 5300 + b'\n') * 200 + '二百零二\r\n末尾'.encode())
    (root / 'mutate.txt').write_text('old\nrepeat repeat\n', encoding='utf-8')
    (root / 'brief-link').symlink_to('brief.txt')
    (root / 'docs/sub').mkdir(parents=True)
    (root / 'docs/sub/note.md').write_text('ticket 7', encoding='utf-8')
    (root / 'docs/top.md').write_bytes(b'header\r\nticket 51\r\nmiss')
    (root / 'docs/skip.txt').write_text('unrelated text', encoding='utf-8')
    (root / 'regex').mkdir()
    (root / 'regex/crlf-flags.txt').write_bytes(b'alpha\r\nbeta\ninside\rtail\nlone\r')
    (root / 'regex/named-classes.txt').write_text(
        ''.join('class' + value + 'end\n' for value in
                [*(chr(code) for code in range(1, 128) if code != 10),
                 'Ω', '１', '١', 'é', 'K', 'ſ', '\u0085', '\u00a0', '😀']),
        encoding='utf-8')
    (root / 'regex/escape.txt').write_text(
        'literal \\d\nliteral 7\nlitmeta .+()|[{}]^$\nlitmeta []-^\nlitmeta \\x64\n',
        encoding='utf-8')
    (root / 'regex/decimal.txt').write_bytes(
        ('decimal 0\n'          # ASCII
         'decimal ١٢\n'         # Arabic-Indic
         'decimal १२\n'         # Devanagari
         'decimal １２\n'       # Fullwidth
         'decimal 𝟡\n'          # Supplementary-plane digit
         'decimal 𑽐\n'          # Kawi digit
         'decimal ²\n'          # Number, Other
         'decimal Ⅻ\n'          # Number, Letter
         'decimal x\n'
         'decimal ٣\r\n'
         'decimal d\n').encode())
    # LF delimits grep records. Include all other White_Space scalars and
    # representative near misses, with the tested character inside a line.
    white_space = '\t\v\f\r \u0085\u00a0\u1680' + ''.join(map(chr, range(0x2000, 0x200b)))
    white_space += '\u2028\u2029\u202f\u205f\u3000'
    non_space = '0𝟡sx\u0084\u0086\u180e\u200b\u202e\u2060\ufeff'
    assert len(white_space) == 24
    (root / 'regex/space.txt').write_bytes(
        (''.join('sep' + char + 'value\n' for char in white_space + non_space) +
         'sep\nvalue\nliteral \\s\nliteral \\S\n').encode())
    (root / 'regex/space-run.txt').write_bytes(
        ('\u3000' * 126 + 'xy\n\t\u2003\u202fxy\n\t\u2003xy\n雪é𝟡\n雪é\n雪é\u3000\n').encode())
    (root / 'regex/controls.txt').write_bytes(
        (''.join('mark' + char + 'end\n' for char in '\t\r\a\v\f nrtavf') +
         'mark\nend\ntrailing\r\n' +
         ''.join('literal \\' + char + '\n' for char in 'nrtavf')).encode())
    visible = root / 'visibility'
    visible.mkdir()
    (visible / '.gitignore').write_text('ignored.txt\n', encoding='utf-8')
    (visible / 'ignored.txt').write_text('ordinary ignored file\n', encoding='utf-8')
    (visible / '.hidden.txt').write_text('hidden marker\n', encoding='utf-8')
    for directory in ('.ordinary', '.git-like'):
        group = visible / directory
        group.mkdir()
        (group / 'nested.txt').write_text('hidden marker\n', encoding='utf-8')
    for directory in ('.git', '.svn', '.hg', '.bzr', '.jj', '.sl'):
        metadata = visible / '.ordinary' / directory / 'internal'
        metadata.mkdir(parents=True)
        (metadata / 'record.txt').write_text('version metadata\n', encoding='utf-8')
    private = root / 'private/.dunlin-fixture'
    private.mkdir(parents=True)
    (private / 'record.txt').write_text('owned private case\n', encoding='utf-8')
    ordered = root / 'ordered'
    ordered.mkdir()
    nanos = 1_600_000_000_000_000_000
    for name, delta in [('z-middle.txt', 200_000_000), ('a-newest.txt', 400_000_000),
                        ('m-oldest.txt', 100_000_000)]:
        path = ordered / name
        path.touch()
        os.utime(path, ns=(nanos + delta, nanos + delta))
    many = root / 'ordered-many'
    many.mkdir()
    for index in range(260):
        path = many / 'num-{:03d}.txt'.format(index)
        path.touch()
        modified = nanos + (260 - index) * 1_000_000_000
        os.utime(path, ns=(modified, modified))
    grammar = root / 'grammar'
    (grammar / 'docs/sub/deep').mkdir(parents=True)
    (grammar / 'other/deep').mkdir(parents=True)
    for name in ('root.txt', 'a.md', 'b.md', 'docs/a.md', 'docs/a.txt',
                 'docs/root.txt', 'docs/note.md', 'docs/sub/note.md',
                 'docs/sub/deep/note.md', 'docs/{literal}.md',
                 'other/deep/z.md', 'other/deep/root.txt'):
        (grammar / name).touch()
    exclusions = root / 'exclusions'
    for folder in ('docs/deep', 'other/docs', 'cache.txt', 'other/keep'):
        (exclusions / folder).mkdir(parents=True)
    for name in ('!', '!flag.txt', 'README.md', 'plain.txt', '.hidden.txt', '.hidden.md',
                 'docs/keep.md', 'docs/deep/keep.md', 'other/docs/keep.md',
                 'cache.txt/persist.md', 'other/keep/persist.md'):
        (exclusions / name).touch()
    grep_filters = root / 'grep-filters'
    for folder in ('sub', '.hidden'):
        (grep_filters / folder).mkdir(parents=True)
    for name in ('main.ts', 'view.tsx', 'plain.txt', '.hidden.ts', 'sub/main.ts', '.hidden/main.ts'):
        (grep_filters / name).write_text('scope needle\n', encoding='utf-8')
    previews = root / 'previews'
    previews.mkdir()
    (previews / 'lines.txt').write_bytes((
        '\n' + 'a' * 1998 + 'é\r\n' + 'b' * 1999 + '😀 cut_here\n' +
        'c' * 24576 + ' late_needle\r\n' + 'd' * 20000 + '\n' +
        'e' * 18000 + ' eof_needle').encode())
    encodings = root / 'encodings'
    encodings.mkdir()
    for name, content in {
            'invalid.txt': b'needle first\n\xff needle second\nneedle third\n',
            'invalid-spans.txt': b'\xff\nneedle end\xff\n\xffneedle\n\xc3(needle\n',
            'binary.txt': b'needle first\n\x00needle second\x00\nneedle fourth\n',
            'long-binary.txt': b'needle first\n' + b'x' * 40000 + b'\x00 needle second\nneedle third\n',
            'bom.txt': b'\xef\xbb\xbfneedle first\nneedle second\n',
            'plain.txt': b'needle ordinary\n',
    }.items():
        (encodings / name).write_bytes(content)
    utf16 = root / 'utf16'
    utf16.mkdir()
    (utf16 / 'tree').mkdir()
    for endian, bom, order in (('le', b'\xff\xfe', 'little'), ('be', b'\xfe\xff', 'big')):
        encoding = 'utf-16-' + endian
        (utf16 / 'tree' / (endian + '.txt')).write_bytes(
            bom + 'needle 界 😀\r\nnext needle\nlast needle'.encode(encoding))
        (utf16 / (endian + '-malformed.txt')).write_bytes(
            bom + 'needle '.encode(encoding) + (0xd800).to_bytes(2, order) +
            'X\nneedle '.encode(encoding) + (0xdc00).to_bytes(2, order) +
            '\nneedle '.encode(encoding) + (0xd800).to_bytes(2, order) + b'\xe8')
        (utf16 / (endian + '-odd.txt')).write_bytes(bom + 'needle '.encode(encoding) + b'\xe8')
        (utf16 / 'tree' / (endian + '-nul.txt')).write_bytes(
            bom + 'needle first\n\x00needle second\x00\nneedle last'.encode(encoding))
    (utf16 / 'explicit-boundary.txt').write_bytes(
        b'\xff\xfe' + ('x' * 8190 + '😀tail').encode('utf-16-le'))
    (utf16 / 'tree/discovered-boundary.txt').write_bytes(
        b'\xfe\xff' + ('y' * 32766 + '😀tail').encode('utf-16-be'))
    (utf16 / 'empty.txt').write_bytes(b'\xff\xfe')
    retention = root / 'retention'
    retention.mkdir()
    for name, count in (('exact.txt', 250), ('rows.txt', 260)):
        (retention / name).write_text(
            ''.join('tick {:03d}\n'.format(i) for i in range(1, count + 1)), encoding='utf-8')
    for folder, counts in (
            ('grouped', [('z', 110), ('a', 55), ('m', 1)]),
            ('grouped-exact', [('z', 98), ('a', 2)]),
            ('grouped-many', [('d-{:03d}'.format(i), 1) for i in range(105)])):
        sample = root / 'grouping' / folder
        for group, (name, count) in enumerate(counts):
            directory = sample / name
            directory.mkdir(parents=True)
            for idx in range(count):
                file = directory / ('{:03d}.txt'.format(idx))
                file.touch()
                when = nanos + (group * 200 + idx if folder != 'grouped-exact'
                                else idx * 2 + group) * 1000000000
                os.utime(file, ns=(when, when))
    rules = root / 'ignore-rules'
    for folder in ('with-git/.git', 'with-git/sub', 'with-git/skip',
                   'with-git/nested/.git', 'with-git/precedence', 'outside'):
        (rules / folder).mkdir(parents=True)
    for name in ('with-git/keep.txt','with-git/omit.txt','with-git/hidden.txt',
                 'with-git/.show.txt','with-git/sub/omit.txt','with-git/skip/keep.txt',
                 'with-git/skip/omit.txt','with-git/sub/root-only.txt','with-git/root-only.txt',
                 'with-git/nested/omit.txt','with-git/precedence/drop.txt',
                 'outside/omit.txt','outside/drop.txt','with-git/#literal.txt','with-git/!literal.txt'):
        (rules / name).write_text('fixture needle\n', encoding='utf-8')
    for name, content in {
            'with-git/.gitignore': 'omit.txt\nskip/\n/root-only.txt\nhidden.txt\n',
            'with-git/.ignore': 'drop.txt\n!.show.txt\n\\#literal.txt\n\\!literal.txt\n',
            'with-git/.rgignore': 'hidden.txt\n!hidden.txt\n',
            'with-git/sub/.gitignore': '!omit.txt\n',
            'with-git/precedence/.gitignore': '!drop.txt\n',
            'outside/.gitignore': 'omit.txt\n',
            'outside/.ignore': 'drop.txt\n',
    }.items():
        (rules / name).write_text(content, encoding='utf-8')
    excluded = root / 'exclude-rules'
    for folder in ('.git/info','sub','nested/.git/info','pruned'):
        (excluded / folder).mkdir(parents=True)
    for name in ('private.txt','pass.txt','root.txt','sub/root.txt','sub/private.txt',
                 'nested/private.txt','nested/inner.txt','pruned/keep.txt'):
        (excluded / name).write_text('exclude needle\n', encoding='utf-8')
    (excluded/'.git/info/exclude').write_text('private.txt\npass.txt\n/root.txt\npruned/\n',encoding='utf-8')
    (excluded/'.gitignore').write_text('!pass.txt\n',encoding='utf-8')
    (excluded/'sub/.gitignore').write_text('!private.txt\n',encoding='utf-8')
    (excluded/'nested/.git/info/exclude').write_text('inner.txt\n',encoding='utf-8')


def run_dunlin(root):
    service = Tools()
    assert sdk.dc_project_tools_open(C.byref(service), str(root).encode(), b'ask')
    sdk.dc_project_tools_enable_dsh_mutations(C.byref(service))
    sampled = Tools()
    if enable_sampling:
        assert sdk.dc_project_tools_open(C.byref(sampled), str(root).encode(), b'ask')
        enable_sampling(C.byref(sampled))
    records, observed = [], {}
    try:
        for fixture in fixtures:
            target = sampled if enable_sampling and fixture.get('sample_glob') else service
            tool, args = fixture['tool'], fixture['args'].copy()
            path = args.get('file_path')
            if fixture.get('external'):
                (root / path).write_text(fixture['external'], encoding='utf-8')
            if fixture.get('absolute'):
                args['file_path'] = str(root / path)
            if tool == 'observe':
                args = {'path': path}
            if 'basis' in fixture:
                args['expected_sha256'] = 'new' if fixture['basis'] == 'new' else observed[path]
            api = ('read_file' if tool == 'observe' else tool).encode()
            payload = sdk.json_tokener_parse(json.dumps(args).encode())
            assert payload
            output = P()
            try:
                approval, effect = C.c_int(), C.c_int()
                error = C.create_string_buffer(256)
                checked = target.check(target.ctx, api, payload, C.byref(approval), C.byref(effect), error, len(error))
                if 'basis' in fixture and checked == 0:
                    assert (approval.value, effect.value) == (1, 1), fixture['id']
                cap = fixture.get('cap', 16384)
                status = target.call(target.ctx, api, payload, None, cap, 3000, C.byref(output))
                encoded = C.string_at(output).decode() if output else ''
                row = dict(id=fixture['id'], accepted=status == 0)
                if fixture.get('boundary') == 'native-glob-pattern-budget':
                    row['status'] = status
                if row['accepted'] and tool in ('read', 'glob', 'grep', 'observe'):
                    data = json.loads(encoded)
                    if tool == 'read':
                        row.update(lines=[dict(number=line['number'], text=line['text']) for line in data['lines']],
                                   totalLines=data['totalLines'])
                    elif tool == 'glob':
                        keep_order = fixture.get('keep_order') or fixture.get('sample_glob')
                        row['paths'] = data['paths'] if keep_order else sorted(data['paths'])
                        if fixture.get('boundary') == 'native-glob-budget':
                            assert len(encoded.encode()) <= cap
                            row['truncated'] = data['truncated']
                        if fixture.get('sample_glob'):
                            row['truncated'] = data['truncated']
                            if 'total' in data:
                                row['total'] = data['total']
                            assert len(encoded.encode()) <= cap
                    elif tool == 'grep':
                        row['matches'] = sorted(data['matches'], key=lambda x: (x['path'], x['lineNumber']))
                        if fixture.get('preview'):
                            row['truncated'] = data['truncated']
                        if fixture.get('count_matches') and data['truncated']:
                            if 'total' in data:
                                row['total'] = data['total']
                            assert len(encoded.encode()) <= cap
                    else:
                        observed[path] = data['sha256']
                if 'basis' in fixture:
                    row['content'] = (root / path).read_text(encoding='utf-8')
                records.append(row)
            finally:
                sdk.json_object_put(payload)
                sdk.dc_free(output)
        return records
    finally:
        if enable_sampling:
            sdk.dc_project_tools_close(C.byref(sampled))
        sdk.dc_project_tools_close(C.byref(service))


def write_trace(name, rows):
    prefix.with_name(prefix.name + '-' + name + '.jsonl').write_text(
        ''.join(json.dumps(row, ensure_ascii=False) + '\n' for row in rows), encoding='utf-8')


with tempfile.TemporaryDirectory(prefix='owned-file-comparison-', dir=scratch) as folder:
    root = Path(folder)
    current = root / 'dunlin'
    seed(current)
    actual = run_dunlin(current)
    common = {x['id'] for x in fixtures if 'boundary' not in x}
    paths = {'absolute-owned', 'symlink-owned'}
    current_by_id = {row['id']: row for row in actual}
    write_trace('inputs', [x for x in fixtures if x['id'] in common])
    write_trace('actual', [row for row in actual if row['id'] in common])
    write_trace('actual-boundaries', [row for row in actual if row['id'] not in common])
    assert all(not current_by_id[id]['accepted'] for id in paths)
    for id in ('regex-digits', 'regex-digits-class', 'regex-digits-class-union'):
        assert current_by_id[id]['matches'] == [
            dict(path='docs/sub/note.md', lineNumber=1, line='ticket 7'),
            dict(path='docs/top.md', lineNumber=2, line='ticket 51'),
        ], current_by_id[id]
    assert current_by_id['regex-crlf-anchor']['matches'] == [
        dict(path='docs/sub/note.md', lineNumber=1, line='ticket 7')], current_by_id['regex-crlf-anchor']
    assert current_by_id['regex-literal-backslash']['matches'] == [
        dict(path='regex/escape.txt', lineNumber=1, line='literal \\d')], current_by_id['regex-literal-backslash']
    assert not current_by_id['glob-dunlin-private']['accepted']
    if reference:
        upstream = root / 'dsh'
        seed(upstream)
        raw = subprocess.check_output(['node', str(ROOT / 'dsh_file_contract_trace.mjs'), str(reference),
                                       str(upstream), str(fixtures_path)], timeout=35)
        # JSON Lines uses LF even when a JSON string contains NEL, LS or PS.
        observed = [json.loads(line) for line in raw.decode().split('\n') if line]
        write_trace('reference', [row for row in observed if row['id'] in common])
        write_trace('reference-boundaries', [row for row in observed if row['id'] not in common])
        assert [row['id'] for row in observed] == [row['id'] for row in actual]
        for expected, result in zip(observed, actual):
            if expected['id'] in common:
                assert expected == result, (expected, result)
            elif expected['id'] in paths:
                assert expected['accepted'] and not result['accepted'], (expected, result)
        upstream_by_id = {row['id']: row for row in observed}
        assert len(upstream_by_id['regex-crlf-anchor']['matches']) == 1
        assert len(upstream_by_id['regex-digits']['matches']) == 2
        assert upstream_by_id['glob-dunlin-private']['paths'] == ['private/.dunlin-fixture/record.txt']
        print('PASS paired C and pinned DSH file operations and observed their explicit boundary differences')
    else:
        print('Recorded C file contracts; verify the traces against the retained reference')
    assert current_by_id['glob-modified-nanoseconds']['paths'] == [
        'ordered/m-oldest.txt', 'ordered/z-middle.txt', 'ordered/a-newest.txt']
    expected = ['ordered-many/num-{:03d}.txt'.format(index) for index in range(259, -1, -1)]
    result = current_by_id['glob-count-prefix']
    assert result['paths'] == expected[:256] and result['truncated'], result
    result = current_by_id['glob-byte-prefix']
    assert 0 < len(result['paths']) < 256 and result['truncated'], result
    assert result['paths'] == expected[:len(result['paths'])], result
    assert current_by_id['glob-brace-budget'] == dict(
        id='glob-brace-budget', accepted=False, status=4)
    for name, number, preview in (
            ('grep-preview-empty', 1, ''),
            ('grep-preview-exact', 2, 'a' * 1998 + 'é'),
            ('grep-preview-multibyte-cut', 3, 'b' * 1999 + ' (line truncated)'),
            ('grep-preview-late', 4, 'c' * 2000 + ' (line truncated)'),
            ('grep-preview-eof', 6, 'e' * 2000 + ' (line truncated)')):
        row = current_by_id[name]
        assert row['matches'] == [dict(path='previews/lines.txt', lineNumber=number, line=preview)], name
        assert not row['truncated'], row
    assert current_by_id['grep-preview-no-match']['matches'] == []
    assert not current_by_id['grep-preview-no-match']['truncated']
    assert current_by_id['grep-preview-native-budget'] == dict(
        id='grep-preview-native-budget', accepted=True, matches=[], truncated=True)
    for case, path in (('grep-retention-exact', 'exact.txt'), ('grep-retention-more', 'rows.txt')):
        row = current_by_id[case]
        assert len(row['matches']) == 250, case
        assert row['matches'] == [
            dict(path='retention/' + path, lineNumber=i, line='tick {:03d}'.format(i))
            for i in range(1, 251)], case
    assert not current_by_id['grep-retention-exact']['truncated']
    assert current_by_id['grep-retention-more']['truncated']
    assert current_by_id['grep-retention-more']['total'] == 260
    row = current_by_id['grep-retention-native-bytes']
    assert row['truncated'] and row['total'] == 260, row
    assert row['matches'] == [dict(path='retention/rows.txt', lineNumber=1, line='tick 001')], row
    grouped = current_by_id['glob-grouping-over-cap']
    assert len(grouped['paths']) == 100 and grouped['total'] == 166 and grouped['truncated']
    wanted = (['grouping/grouped/z/{:03d}.txt'.format(i) for i in range(50)] +
              ['grouping/grouped/a/{:03d}.txt'.format(i) for i in range(49)] +
              ['grouping/grouped/m/000.txt'])
    assert grouped['paths'] == wanted
    exact = current_by_id['glob-grouping-exact']
    assert len(exact['paths']) == 100 and not exact['truncated'] and 'total' not in exact
    assert exact['paths'][:4] == [
        'grouping/grouped-exact/' + path for path in ('z/000.txt', 'a/000.txt', 'z/001.txt', 'a/001.txt')]
    many = current_by_id['glob-grouping-many-entries']
    assert many['paths'] == ['grouping/grouped-many/d-{:03d}/000.txt'.format(i) for i in range(100)]
    assert many['truncated'] and many['total'] == 105
    sampled_budget = current_by_id['glob-grouping-native-budget']
    assert sampled_budget['truncated'] and sampled_budget['total'] == 166
    assert 0 < len(sampled_budget['paths']) < 100 and sampled_budget['paths'] == wanted[:len(sampled_budget['paths'])]
