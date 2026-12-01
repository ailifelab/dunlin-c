"""Run DSH file search overflow through the real desktop Agent and a local model."""
import ctypes as C
import hashlib
import http.server
import json
import os
from pathlib import Path
import sys
import tempfile
import threading
from desktop_fixture_sqlite import isolated_sqlite

sdk = C.CDLL(str(Path(sys.argv[1]).resolve()))
P, S = C.c_void_p, C.c_char_p
for name, args, restype in (
        ('dc_open', [S], P), ('dc_close', [P], None), ('dc_free', [P], None),
        ('dc_add_chat', [P, S, S, S], C.c_int), ('dc_run', [P, S, S, S, P], P),
        ('dc_delete_chat', [P, S], C.c_int)):
    function = getattr(sdk, name)
    function.argtypes, function.restype = args, restype

state = {}
faults = []


def tool_call(name, args):
    return dict(role='assistant', content=None, tool_calls=[
        dict(id='owned-' + name, type='function', function=dict(name=name, arguments=json.dumps(args)))])


class Model(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        try:
            request = json.loads(self.rfile.read(int(self.headers['content-length'])))
            last = request['messages'][-1]
            search = state['tool']
            if last['role'] == 'user':
                state['mode'] = last['content']
                names = {entry['function']['name'] for entry in request['tools']}
                if state['mode'] == 'normal profile':
                    assert 'read_search_result' not in names
                    message = tool_call(search, state['args'])
                elif state['mode'] in ('initial search', 'atomic fault'):
                    assert 'read_search_result' in names
                    message = tool_call(search, state['args'])
                elif state['mode'] == 'oversized search':
                    message = tool_call('grep', dict(pattern='^needle', path='big.txt'))
                else:
                    assert 'read_search_result' in names
                    message = tool_call('read_search_result', dict(
                        handle=state['handle'], offset=state['offset'], max_bytes=16384))
            elif last.get('tool_call_id') == 'owned-' + search:
                assert state['mode'] != 'atomic fault', 'uncommitted search receipt reached model'
                result = json.loads(last['content'])
                rows = result['paths' if search == 'glob' else 'matches']
                if state['mode'] == 'normal profile':
                    assert len(rows) == (110 if search == 'glob' else 250) and 'fullResult' not in result
                    message = dict(role='assistant', content='Ordinary list checked.')
                elif state['mode'] == 'oversized search':
                    assert result['truncated'] and result['total'] == 550
                    assert rows and 'fullResult' not in result
                    message = dict(role='assistant', content='Oversized list checked.')
                else:
                    assert result['truncated'] and result['total'] == (110 if search == 'glob' else 260)
                    assert len(rows) == (100 if search == 'glob' else 250)
                    assert 'fullResult' in result, search + ' spill locator missing'
                    if search == 'grep':
                        order = list(dict.fromkeys(row['path'] for row in rows))
                        assert sorted(order) == ['rows-a.txt','rows-b.txt']
                        state['expected'] = 'Found 260 matches\n\n' + '\n\n'.join(
                            path + '\n' + '\n'.join(
                                'Line {}: needle 界{:03d}'.format(i,i) for i in range(1,131))
                            for path in order)
                        state['first_boundary'] = len(('Found 260 matches\n\n' + order[0] + '\nLine 1: needle ').encode())
                    state['handle'] = result['fullResult']['handle']
                    state['bytes'] = result['fullResult']['bytes']
                    message = tool_call('read_search_result', dict(
                        handle=state['handle'], offset=0, max_bytes=state['first_boundary']+1))
            else:
                assert last.get('tool_call_id') == 'owned-read_search_result'
                if state['mode'] == 'foreign chat':
                    assert 'unavailable' in last['content'], last
                    state['denied'] = True
                else:
                    page = json.loads(last['content'])
                    assert page['offset'] == state.get('offset', 0)
                    assert page['totalBytes'] == state['bytes']
                    state['offset'] = page['nextOffset']
                    state['pages'].append(page['text'])
                    assert ('sha' not in state or state['sha'] == page['sha256'])
                    state['sha'] = page['sha256']
                message = dict(role='assistant', content='Readback checked.')
            finish = 'tool_calls' if 'tool_calls' in message else 'stop'
            body = json.dumps(dict(choices=[dict(message=message, finish_reason=finish)])).encode()
            self.send_response(200)
            self.send_header('Content-Type', 'application/json')
            self.send_header('Content-Length', str(len(body)))
            self.end_headers()
            self.wfile.write(body)
        except Exception as error:
            faults.append(repr(error))
            self.send_error(500)


def exercise(search):
    with tempfile.TemporaryDirectory(prefix='dunlin-glob-spill-') as directory,         http.server.HTTPServer(('127.0.0.1', 0), Model) as server:
        root = Path(directory)
        workspace = root / 'workspace'
        config_root = root / 'private'
        config_root.mkdir(mode=0o700)
        (workspace / 'tree/z').mkdir(parents=True)
        (workspace / 'tree/a').mkdir()
        paths = ['tree/z/界{:03d}.txt'.format(i) for i in range(109)] + ['tree/a/终.txt']
        for index, name in enumerate(paths):
            path = workspace / name
            path.touch()
            os.utime(path, (1600000000 + index, 1600000000 + index))
        state.clear()
        state.update(tool=search, pages=[])
        if search == 'glob':
            state.update(args=dict(pattern='*.txt', path='tree'), expected='\n'.join(paths), first_boundary=133)
        else:
            state['args'] = dict(pattern='^needle', include='rows-*.txt')
            for name in ('rows-a.txt','rows-b.txt'):
                (workspace/name).write_text(''.join('needle 界{:03d}\n'.format(i) for i in range(1,131)), encoding='utf-8')
            (workspace/'big.txt').write_text(('needle '+'x'*2100+'\n')*550, encoding='utf-8')
        threading.Thread(target=server.serve_forever, daemon=True).start()
        config = dict(base_url='http://127.0.0.1:{}/v1'.format(server.server_port),
                      model='owned', protocol='chat', stream=False, desktop_tools='readOnly')

        def run(store, chat, text, profile=True, expected='completed'):
            settings = dict(config)
            if profile:
                settings['desktop_file_profile'] = 'dsh-rc3'
            result = sdk.dc_run(store, chat, json.dumps(settings).encode(), text.encode(), None)
            assert result
            try:
                output = json.loads(C.string_at(result))
                assert output['status'] == expected and not faults, (output, faults)
            finally:
                sdk.dc_free(result)

        store = sdk.dc_open(os.fsencode(config_root))
        assert store
        try:
            for chat in (b'primary', b'other', b'ordinary', b'fault'):
                assert sdk.dc_add_chat(store, chat, chat, os.fsencode(workspace))
            run(store, b'ordinary', 'normal profile', profile=False)
            run(store, b'primary', 'initial search')
            assert state['offset'] == state['first_boundary'] < state['bytes']
            if search == 'grep':
                run(store, b'ordinary', 'oversized search')
        finally:
            sdk.dc_close(store)
        (workspace / paths[-1]).unlink()
        (workspace / 'tree/a/replacement.txt').touch()
        if search == 'grep':
            changed = workspace / 'rows-a.txt'
            text = changed.read_text(encoding='utf-8')
            changed.write_text(text.replace('界001', 'changed', 1), encoding='utf-8')
        store = sdk.dc_open(os.fsencode(config_root))
        assert store
        try:
            run(store, b'primary', 'continued read')
            assert state['offset'] == state['bytes'] and state['expected'] == ''.join(state['pages'])
            assert state['sha'] == hashlib.sha256(state['expected'].encode()).hexdigest()
            run(store, b'other', 'foreign chat')
            assert state['denied']
            db_path = config_root / 'conversations.sqlite'
            with isolated_sqlite.connect(db_path) as sql:
                sql.execute("CREATE TRIGGER owned_fail_glob BEFORE INSERT ON attachment_messages "
                            "WHEN NEW.owner='fault' BEGIN SELECT RAISE(ABORT,'fixture'); END")
            run(store, b'fault', 'atomic fault', expected='failed')
            with isolated_sqlite.connect(db_path) as sql:
                assert sql.execute("SELECT owner FROM attachment_messages").fetchall() == [('primary',)]
                checkpoint, = sql.execute("SELECT state FROM chats WHERE id='fault'").fetchone()
                assert not any(m.get('role') == 'tool' for m in json.loads(checkpoint)['messages'])
            assert sdk.dc_delete_chat(store, b'primary')
            with isolated_sqlite.connect(db_path) as sql:
                assert sql.execute("SELECT count(*) FROM attachment_resources").fetchone() == (0,)
        finally:
            sdk.dc_close(store)
            server.shutdown()

for search in ('glob', 'grep'):
    exercise(search)
    print('PASS {} overflow persists, pages, denies foreign reads, rolls back with receipt and collects on deletion'.format(search))
