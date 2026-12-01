"""Run ordinary native chat sends against synthetic local model endpoints."""
import ctypes as C
import http.server
import json
import os
from pathlib import Path
import sqlite3
import subprocess
import sys
import tempfile
import threading
import time

from desktop_knowledge_agent_hybrid import call, encode, FixtureServer, P, S, sdk

# The shared fixture module follows the same SDK argument contract.
for name, args, result in (
    ('dc_identity_open', [S], P), ('dc_identity_close', [P], None),
    ('dc_identity_request', [P, S], P),
):
    function = getattr(sdk, name)
    function.argtypes, function.restype = args, result


class Peer(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        payload = json.loads(self.rfile.read(int(self.headers['Content-Length'])))
        if self.path == '/v1/embeddings':
            self.server.queries.append((payload['input'], self.headers.get('Authorization')))
            marker = {'beacon cancel': 'embedding-held', 'beacon identity': 'identity-held'}.get(payload['input'])
            if marker:
                (self.server.root / marker).touch()
                self.server.release.wait(12)
            result = {'object': 'list', 'model': payload['model'],
                      'data': [{'object': 'embedding', 'index': 0, 'embedding': [1.0, 0.0]}]}
            body, format = encode(result), 'application/json'
        else:
            record = next(m['content'] for m in reversed(payload['messages']) if m['role'] == 'user')
            self.server.turns.append(record)
            response = dict(role='assistant', content='NATIVE_MODEL_DONE')
            if payload.get('stream'):
                body = b'data: ' + encode(dict(choices=[dict(index=0, delta=response, finish_reason='stop')]))
                body += b'\n\ndata: [DONE]\n\n'
                format = 'text/event-stream'
            else:
                body = encode(dict(choices=[dict(index=0, message=response, finish_reason='stop')]))
                format = 'application/json'
        self.send_response(200)
        self.send_header('Content-Type', format)
        self.send_header('Content-Length', str(len(body)))
        self.end_headers()
        try:
            self.wfile.write(body)
        except (BrokenPipeError, ConnectionResetError):
            pass


def seed(root, port):
    state, work = root / 'state', root / 'work'
    state.mkdir(mode=0o700)
    work.mkdir()
    registry = sdk.dc_identity_open(os.fsencode(state))
    assert registry
    try:
        identity, = (row for row in call(registry, sdk.dc_identity_request, 'list') if row['selected'])
        call(registry, sdk.dc_identity_request, 'create', id='another', name='Second Agent Identity',
             kind='person', members=[])
    finally:
        sdk.dc_identity_close(registry)
    directory = Path(identity['directory'])
    store = sdk.dc_open(os.fsencode(directory))
    assert store and sdk.dc_bind_identity(store, identity['id'].encode())
    try:
        profile = dict(id='fixture', name='Fixture', endpoint='http://127.0.0.1:{}/v1'.format(port),
                       model='fixture-native', protocolName='chat', maxOutput=256, authentication='none')
        call(store, sdk.dc_workspace_request, 'config.save', revision=0, providers=[], models=[profile])
        assert sdk.dc_add_chat(store, b'owned', b'Owned Agent Chat', os.fsencode(work))
        call(store, sdk.dc_workspace_request, 'chats.update', id='owned', field='model', value='fixture')
        call(store, sdk.dc_knowledge_vector_call, 'local.configure', enabled=True, port=port, ipv6=False,
             requiresBearer=False, wireModel='fixture-embedding', version='v1', dimensions=2)
        for id, text, coefficients in [('lexical', 'A beacon provides visual warning.', [0, 1]),
                                        ('semantic', '港口的灯照亮航道。', [1, 0])]:
            call(store, sdk.dc_knowledge_call, 'knowledge.add', id=id, scope='global', scopeID='', name=id, text=text)
            job = call(store, sdk.dc_knowledge_vector_call, 'next')
            assert job['node'] == id + ':chunk:0', job
            call(store, sdk.dc_knowledge_vector_call, 'commit', job=job['job'], ticket=job['ticket'], vector=coefficients)
    finally:
        sdk.dc_close(store)
    return state, directory


def wait(label, condition, seconds=10):
    deadline = time.monotonic() + seconds
    while not condition():
        if time.monotonic() >= deadline:
            raise AssertionError('Timed out: ' + label)
        time.sleep(0.05)


def run_gtk(app, root, state, directory, server):
    from desktop_catalog_native_fixture import GtkCatalogControls
    (directory / 'linux-settings.ini').write_text('[interface]\nrag=true\n')
    env = dict(os.environ, GDK_BACKEND='x11', NO_AT_BRIDGE='0', GTK_MODULES='gail:atk-bridge')
    with (root / 'gtk.log').open('w+') as log:
        process = subprocess.Popen([app, '--data-dir', str(state)], env=env, stdout=log, stderr=log)
        controls = GtkCatalogControls(process)
        atspi = controls.atspi

        def send(prompt):
            entry = next(n for n in controls.visible() if n.get_role() == atspi.Role.TEXT
                         and n.get_state_set().contains(atspi.StateType.EDITABLE))
            assert entry.get_editable_text_iface().set_text_contents(prompt)
            controls.click('发送')

        def click(node):
            # Physical activation keeps modal GTK confirmation and AT-SPI
            # inspection on separate event loops inside this Xvfb session.
            x11 = C.CDLL('libX11.so.6')
            xtest = C.CDLL('libXtst.so.6')
            x11.XOpenDisplay.argtypes, x11.XOpenDisplay.restype = [S], P
            x11.XCloseDisplay.argtypes = [P]
            xtest.XTestFakeMotionEvent.argtypes = [P, C.c_int, C.c_int, C.c_int, C.c_ulong]
            xtest.XTestFakeButtonEvent.argtypes = [P, C.c_uint, C.c_int, C.c_ulong]
            box = node.get_component_iface().get_extents(atspi.CoordType.SCREEN)
            display = x11.XOpenDisplay(None)
            assert display and box.width > 0 and box.height > 0
            try:
                assert xtest.XTestFakeMotionEvent(display, -1, box.x + box.width // 2, box.y + box.height // 2, 0)
                assert xtest.XTestFakeButtonEvent(display, 1, 1, 0)
                assert xtest.XTestFakeButtonEvent(display, 1, 0, 0)
            finally:
                x11.XCloseDisplay(display)

        def count_assistant():
            with sqlite3.connect((directory / 'conversations.sqlite').as_uri() + '?mode=ro', uri=True) as conn:
                return conn.execute("SELECT count(*) FROM chats, json_each(json_extract(state,'$.messages'))"
                    " WHERE chats.id='owned' AND json_extract(value,'$.role')='assistant'").fetchone()[0]

        try:
            cell = controls.find('Owned Agent Chat')
            table = cell.get_parent().get_table_iface()
            assert table
            for row in range(table.get_n_rows()):
                entry = table.get_accessible_at(row, 0)
                if entry and entry.get_name() == 'Owned Agent Chat':
                    assert table.add_row_selection(row)
                    break
            else:
                raise AssertionError('Missing seeded GTK chat row')
            wait('chat selected', lambda: any(n.get_name() == 'Owned Agent Chat' and
                n.get_role() == atspi.Role.LABEL for n in controls.visible()))
            send('beacon initial')
            wait('completed turn', lambda: count_assistant() == 1)
            send('beacon cancel')
            wait('held embedding', lambda: (root / 'embedding-held').exists())
            controls.click('当前身份')
            picker = controls.find('本机身份', action=True, dialog='身份与家庭')
            assert picker.do_action(0)
            wait('second identity option', lambda: any(n.get_name() == 'Second Agent Identity' and
                n.get_role() == atspi.Role.MENU_ITEM for n in controls.visible()))
            option = next(n for n in controls.visible() if n.get_name() == 'Second Agent Identity' and
                          n.get_role() == atspi.Role.MENU_ITEM)
            assert option.do_action(0)
            click(controls.find('切换', action=True, dialog='身份与家庭'))
            click(controls.find('停止并切换', action=True))

            def switched():
                with sqlite3.connect((state / 'identities.sqlite').as_uri() + '?mode=ro', uri=True) as conn:
                    return conn.execute('SELECT selected FROM identity_state').fetchone()[0] == 'another'
            wait('identity changed before held response', switched, seconds=7)
            assert count_assistant() == 1
            server.release.set()
            print('PASS GTK ordinary chat used fusion and switched identities before the held lookup returned')
        except BaseException:
            print([(node.get_role_name(), node.get_name()) for node in controls.visible()])
            raise
        finally:
            server.release.set()
            if process.poll() is None:
                process.terminate()
                try:
                    process.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    process.kill()
                    process.wait(timeout=5)
            log.seek(0)
            print(log.read()[-3500:], end='')


with tempfile.TemporaryDirectory(prefix='dunlin-native-agent-knowledge-') as directory:
    with FixtureServer(('127.0.0.1', 0), Peer) as server:
        server.root, server.release = Path(directory), threading.Event()
        server.queries, server.turns = [], []
        state, identity = seed(server.root, server.server_port)
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            app, kind = sys.argv[2:4]
            if kind == 'mac':
                subprocess.run([app, directory, '--data-dir', str(state)], check=True, timeout=34)
            else:
                run_gtk(app, server.root, state, identity, server)
            expected = [('beacon initial', None), ('beacon cancel', None)]
            if kind == 'mac':
                expected.append(('beacon identity', None))
            assert server.queries == expected, server.queries
            direct = json.loads(server.turns[0].splitlines()[-1])['references']
            assert {r['id'] for r in direct} == {'lexical:chunk:0', 'semantic:chunk:0'}, direct
            assert server.turns[0].startswith('beacon initial')
            assert len(server.turns) == (2 if kind == 'mac' else 1), server.turns
            if kind == 'mac':
                assert server.turns[1] == 'beacon permission off', server.turns[1]
            print('PASS local embedding request and exact authorized references in the native model projection')
        finally:
            server.release.set()
            server.shutdown()
            thread.join()
