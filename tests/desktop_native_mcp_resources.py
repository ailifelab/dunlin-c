"""Native GTK and AppKit approval controls against an owned MCP/model fixture."""
import base64
import ctypes as C
from contextlib import ExitStack
import http.server
import json
import os
from pathlib import Path
import re
import secrets
import socketserver
import ssl
import subprocess
import sys
import tempfile
import threading
import time

backend, sdk_path, entry_path = sys.argv[1:4]
durable_binary = os.environ.get('DUNLIN_TEST_MCP_DURABLE') == '1'
report = Path(sys.argv[4])
tls_args = sys.argv[5:]
credential_ui = bool(tls_args and tls_args[0] == '--gtk-tls-ui')
assert not tls_args or (backend == 'gtk' and len(tls_args) == 3
                        and tls_args[0] in ('--gtk-tls', '--gtk-tls-ui'))
sdk = C.CDLL(str(Path(sdk_path).resolve()))
P, S = C.c_void_p, C.c_char_p
for name, arguments, result in (
    ('dc_identity_open', [S], P), ('dc_identity_request', [P, S], P),
    ('dc_identity_close', [P], None), ('dc_open', [S], P), ('dc_close', [P], None),
    ('dc_workspace_request', [P, S], P), ('dc_read_view', [S, S], P),
    ('dc_add_chat', [P, S, S, S], C.c_int), ('dc_free', [P], None),
):
    function = getattr(sdk, name)
    function.argtypes, function.restype = arguments, result

resource_calls, observations, errors = [], [], []
document = 'fixture://native/resource'
binary = 'fixture://native/binary'
resource_text = 'Native resource 中文 6774'
completion = 'NATIVE_MCP_RESOURCE_COMPLETED'
prompt = 'Use the owned MCP resource fixture'


class Handler(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def post_mcp(self, request):
        method = request['method']
        if 'id' not in request:
            return None
        if method == 'initialize':
            return dict(protocolVersion='2025-11-25', capabilities={'resources': {}},
                        serverInfo={'name': 'Owned resource-only server', 'version': '1'})
        params = request.get('params', {})
        resource_calls.append((method, params))
        if method == 'resources/list':
            return {'resources': [{'uri': document, 'name': 'Owned native document'}]}
        if method == 'resources/templates/list':
            return {'resourceTemplates': [{'uriTemplate': 'fixture://native/{id}', 'name': 'Owned template'}]}
        assert method == 'resources/read' and params == {'uri': document}, request
        return {'contents': [{'uri': document, 'text': resource_text},
                             {'uri': binary, 'mimeType': 'application/octet-stream', 'blob': 'AQID'}]}

    def post_model(self, request):
        messages = request['messages']
        assert next(m['content'] for m in reversed(messages) if m['role'] == 'user') == prompt
        aliases = {row['function']['name']: row['function'] for row in request['tools']
                   if row['function']['name'].startswith('mcp__resource_')}
        assert len(aliases) == 3 and all('owned_docs' in f['description'] for f in aliases.values())
        tools = [json.loads(m['content']) for m in messages if m['role'] == 'tool']
        for index, observed in enumerate(tools):
            assert observed['serverName'] == 'owned_docs', observed
            if index == 0:
                assert [row['uri'] for row in observed['resources']] == [document]
            elif index == 1:
                assert [row['uriTemplate'] for row in observed['resourceTemplates']] == ['fixture://native/{id}']
            else:
                item = observed['contents'][1]
                metadata = {key: value for key, value in item.items() if key != 'attachment'}
                assert observed['contents'][0] == {'uri': document, 'text': resource_text}
                assert len(observed['contents']) == 2 and metadata == {
                    'uri': binary, 'mimeType': 'application/octet-stream', 'binaryBytes': 3}, observed
                if durable_binary:
                    assert item['attachment']['bytes'] == 3 and 'AQID' not in json.dumps(messages)
        observations.append({'modelStep': len(tools), 'resourceResults': tools})
        if len(tools) == 3:
            return {'role': 'assistant', 'content': completion}
        prefix = 'mcp__resource_' + ('list', 'templates', 'read')[len(tools)] + '_'
        alias, = [name for name in aliases if name.startswith(prefix)]
        arguments = {'uri': document} if len(tools) == 2 else {}
        return dict(role='assistant', content=None, tool_calls=[
            dict(id='native-resource-' + str(len(tools)), type='function',
                 function=dict(name=alias, arguments=json.dumps(arguments)))])

    def do_POST(self):
        try:
            request = json.loads(self.rfile.read(int(self.headers['Content-Length'])))
            content_type = 'application/json'
            if self.path == '/mcp':
                if self.server.bearer:
                    self.server.mcp_requests += 1
                    if self.headers.get('Authorization') != 'Bearer ' + self.server.bearer:
                        self.send_response(401)
                        self.send_header('Content-Length', '0')
                        self.end_headers()
                        return
                reply = self.post_mcp(request)
                if reply is None:
                    self.send_response(202)
                    self.send_header('Content-Length', '0')
                    self.end_headers()
                    return
                payload = json.dumps(dict(jsonrpc='2.0', id=request['id'], result=reply)).encode()
            else:
                assert self.path == '/v1/chat/completions', self.path
                reply = self.post_model(request)
                finish = 'tool_calls' if 'tool_calls' in reply else 'stop'
                if request.get('stream'):
                    for index, call in enumerate(reply.get('tool_calls', [])):
                        call['index'] = index
                    events = [{'choices': [{'index': 0, 'delta': reply, 'finish_reason': None}]},
                              {'choices': [{'index': 0, 'delta': {}, 'finish_reason': finish}]}]
                    payload = (''.join('data: ' + json.dumps(event) + '\n\n' for event in events)
                               + 'data: [DONE]\n\n').encode()
                    content_type = 'text/event-stream'
                else:
                    payload = json.dumps({'choices': [
                        {'index': 0, 'message': reply, 'finish_reason': finish}]}).encode()
            self.send_response(200)
            self.send_header('Content-Type', content_type)
            self.send_header('Content-Length', str(len(payload)))
            self.end_headers()
            self.wfile.write(payload)
        except (BrokenPipeError, ConnectionResetError):
            pass
        except Exception as ex:
            errors.append(repr(ex))
            self.send_error(500)


class Server(socketserver.ThreadingMixIn, http.server.HTTPServer):
    daemon_threads = True
    bearer = None
    mcp_requests = 0


def take(raw):
    assert raw
    try:
        result = json.loads(C.string_at(raw))
        assert result['ok'], result
        return result.get('data')
    finally:
        sdk.dc_free(raw)


def seed(folder, endpoint):
    state, project = folder / 'state', folder / 'project'
    state.mkdir(mode=0o700)
    project.mkdir(mode=0o700)
    catalog = sdk.dc_identity_open(os.fsencode(state))
    assert catalog
    try:
        identity = Path(next(row['directory'] for row in take(
            sdk.dc_identity_request(catalog, b'{"op":"list"}')) if row['selected']))
    finally:
        sdk.dc_identity_close(catalog)
    store = sdk.dc_open(os.fsencode(identity))
    assert store
    try:
        provider = dict(id='fixture', routeID='owned', name='Fixture', endpoint=endpoint + '/v1',
                        protocolName='chat', authentication='none')
        profile = dict(provider, id='profile', providerID='fixture', model='fixture-model',
                       maxOutput=512, contextLimit=262144, contextBudget=32768)
        del profile['routeID']
        for row in [dict(op='config.save', revision=0, providers=[provider], models=[profile]),
                    dict(op='projects.create', id='owned', name='Owned resource project',
                         path=str(project), model='profile', policy='ask', instructions='', context=[])]:
            take(sdk.dc_workspace_request(store, json.dumps(row).encode()))
        assert sdk.dc_add_chat(store, b'resource-chat', b'Owned resource chat', os.fsencode(project))
        take(sdk.dc_workspace_request(store, b'{"op":"chats.update","id":"resource-chat","field":"model","value":"profile"}'))
    finally:
        sdk.dc_close(store)
    (identity / 'settings.json').write_text(json.dumps(dict(profileID='profile', defaultProfileID='profile')))
    return state, identity


def gtk_controls(process, endpoint, identity, secure, action_file):
    import gi
    gi.require_version('Atspi', '2.0')
    from gi.repository import Atspi, GLib
    Atspi.init()

    def walk(node):
        yield node
        for index in range(node.get_child_count()):
            child = node.get_child_at_index(index)
            if child:
                yield from walk(child)

    def nodes():
        desktop = Atspi.get_desktop(0)
        for index in range(desktop.get_child_count()):
            app = desktop.get_child_at_index(index)
            if app and app.get_process_id() == process.pid:
                return list(walk(app))
        return []

    def wait(label, check):
        deadline = time.monotonic() + 18
        stale = 0
        while time.monotonic() < deadline:
            assert process.poll() is None, process.returncode
            assert not errors, errors
            try:
                item = check()
            except GLib.Error as error:
                if not re.search(r'object /org/a11y/atspi/accessible/\d+ does not exist\b', error.message):
                    raise
                # GTK can replace the accessible between a tree walk and a property read.
                stale += 1
                item = None
            if item:
                if stale:
                    print('PASS GTK re-acquired {} stale accessible snapshot(s) while waiting for {}'.format(stale, label))
                return item
            time.sleep(.08)
        raise AssertionError((label, 'AT-SPI invalidated {} snapshots'.format(stale)))

    def button(label):
        return next((node for node in nodes() if node.get_name() == label and node.get_n_actions()
                     and node.get_state_set().contains(Atspi.StateType.SHOWING)), None)

    def click(label):
        node = wait(label, lambda: button(label))
        if credential_ui:
            rect = node.get_component_iface().get_extents(Atspi.CoordType.SCREEN)
            assert rect.width > 0 and rect.height > 0, label
            subprocess.run(['xdotool', 'mousemove', str(rect.x + rect.width // 2),
                            str(rect.y + rect.height // 2), 'click', '1'], check=True, timeout=5)
        else:
            assert node.do_action(0), label

    def status(text):
        return any((node.get_name() or '').startswith(text) for node in nodes())

    def expect_missing_credential():
        before = secure.mcp_requests
        click('检查已保存的连接与工具列表')
        wait('missing credential feedback', lambda: status('无法读取 MCP 凭据'))
        assert secure.mcp_requests == before, 'Missing credentials reached the HTTPS peer'

    def set_credential(action, label):
        if credential_ui:
            click('管理凭据…')
            def credential_dialog():
                return next((node for node in nodes() if node.get_role() == Atspi.Role.DIALOG
                             and node.get_name() == 'MCP 凭据'), None)
            dialog = wait('native credential dialog', credential_dialog)
            if action.startswith('+'):
                entry = next(node for node in walk(dialog) if node.get_role() == Atspi.Role.PASSWORD_TEXT)
                assert entry.get_editable_text_iface().set_text_contents(action[1:])
                click('保存凭据')
            else:
                click('移除凭据')
            wait(label, lambda: not credential_dialog() and status('凭据已更新'))
            return
        stage = action_file.with_suffix('.pending')
        with os.fdopen(os.open(stage, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600), 'w') as raw:
            raw.write(action)
        stage.rename(action_file)
        click('管理凭据…')
        wait(label, lambda: not action_file.exists() and status('凭据已更新'))

    def editor(container):
        top = next((node for node in nodes() if node.get_name() == container
                    and node.get_role() in (Atspi.Role.FRAME, Atspi.Role.DIALOG)), None)
        return next((node for node in walk(top) if node.get_role() == Atspi.Role.TEXT
                     and node.get_state_set().contains(Atspi.StateType.EDITABLE)), None) if top else None

    click('设置…')
    click('MCP 工具')
    click('配置 MCP 工具服务器…')
    config = dict(serverName='owned_docs', enabled=True, url=endpoint + '/mcp',
                  transport='streamable-http', toolCallTimeoutMs=3000)
    if secure:
        config['authentication'] = 'bearer'
    box = wait('MCP settings editor', lambda: editor('MCP 工具'))
    assert box.get_editable_text_iface().set_text_contents(json.dumps([config]))
    click('保存服务器')
    wait('settings saved', lambda: status('已保存，回读配置'))
    if secure:
        expect_missing_credential()
        set_credential('+' + secure.bearer, 'bearer saved through native vault')
    click('检查已保存的连接与工具列表')
    wait('native MCP probe result', lambda: any(
        all('mcp__resource_' + name + '_' in (node.get_name() or '')
            for name in ('list', 'templates', 'read')) for node in nodes()))
    assert resource_calls == [], resource_calls
    click('关闭')

    def select_project_chat():
        tree = next((node for node in nodes() if node.get_role() == Atspi.Role.TREE_TABLE), None)
        if tree is None:
            return False
        table = tree.get_table_iface()
        for row in range(table.get_n_rows()):
            cell = table.get_accessible_at(row, 0)
            if cell and cell.get_name() == 'Owned resource chat':
                return table.add_row_selection(row)
        return False

    wait('select seeded project chat', select_project_chat)
    wait('project-chat title', lambda: any(node.get_role() == Atspi.Role.LABEL
        and node.get_name() == 'Owned resource chat' for node in nodes()))
    chat_box = wait('chat editor', lambda: next((node for node in nodes()
        if node.get_role() == Atspi.Role.TEXT and node.get_state_set().contains(Atspi.StateType.EDITABLE)
        and node.get_state_set().contains(Atspi.StateType.SHOWING)), None))
    assert chat_box.get_editable_text_iface().set_text_contents(prompt)
    click('发送')
    for index in range(3):
        wait('native approval', lambda: button('仅允许这一次'))
        assert len(resource_calls) == index, resource_calls
        click('仅允许这一次')
        wait('resource after approval', lambda: len(resource_calls) == index + 1)
    wait('committed native result', lambda: any(
        row.get('content') == completion for row in take(sdk.dc_read_view(
            os.fsencode(identity), b'{"op":"chat.messages","chat":"resource-chat"}'))))
    if secure:
        assert secure.mcp_requests >= 4
        click('设置…')
        click('MCP 工具')
        click('配置 MCP 工具服务器…')
        set_credential('-', 'bearer removed from native vault')
        expect_missing_credential()
        click('关闭')
        token = secure.bearer.encode()
        for path in identity.iterdir():
            if path.is_file() and (path.suffix == '.json' or '.sqlite' in path.name):
                assert token not in path.read_bytes(), 'Plaintext in an owned state file'
        print('PASS GTK native Bearer save/probe/read/remove; missing credential stops before network')
    print('PASS GTK settings save/probe, chat composer and three native one-time resource approvals')


with tempfile.TemporaryDirectory(prefix='dunlin-native-resource-') as directory, ExitStack() as peers:
    server = peers.enter_context(Server(('127.0.0.1', 0), Handler))
    folder = Path(directory)
    endpoint = f'http://127.0.0.1:{server.server_port}'
    secure = None
    mcp_endpoint = endpoint
    if tls_args:
        secure = peers.enter_context(Server(('127.0.0.1', 0), Handler))
        secure.bearer = secrets.token_urlsafe(24)
        tls = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        tls.load_cert_chain(*tls_args[1:])
        secure.socket = tls.wrap_socket(secure.socket, server_side=True)
        mcp_endpoint = f'https://127.0.0.1:{secure.server_port}'
    state, identity = seed(folder, endpoint)
    home = folder / 'home'
    home.mkdir(mode=0o700)
    env = dict(os.environ, HOME=str(home), XDG_CONFIG_HOME=str(folder/'config'),
               XDG_CACHE_HOME=str(folder/'cache'), XDG_DATA_HOME=str(folder/'data'))
    action_file = folder / 'credential-action'
    if secure and not credential_ui:
        env['DUNLIN_TEST_MCP_CREDENTIAL_ACTION'] = str(action_file)
    entry = str(Path(entry_path).resolve())
    entry_args = [entry, '--data-dir', str(state)]
    if backend == 'macos':
        entry_args.insert(1, endpoint + '/mcp')
    elif backend == 'gtk':
        env.update(GDK_BACKEND='x11', NO_AT_BRIDGE='0', GTK_MODULES='gail:atk-bridge')
    else:
        raise ValueError(backend)
    for peer in (server, secure) if secure else (server,):
        threading.Thread(target=peer.serve_forever, daemon=True).start()
        peers.callback(peer.shutdown)
    try:
        with (folder / 'native.log').open('wb') as log:
            process = subprocess.Popen(entry_args, env=env, stdout=log, stderr=log)
            try:
                if backend == 'gtk':
                    gtk_controls(process, mcp_endpoint, identity, secure, action_file)
                else:
                    assert process.wait(timeout=70) == 0
            finally:
                if process.poll() is None:
                    process.terminate()
                    try:
                        process.wait(timeout=5)
                    except subprocess.TimeoutExpired:
                        process.kill()
                        process.wait()
    finally:
        print((folder / 'native.log').read_text(encoding='utf-8', errors='replace')[-6000:], flush=True)
        report.write_text(json.dumps({'model': observations, 'wire': resource_calls, 'errors': errors},
                                     ensure_ascii=False, indent=2) + '\n', encoding='utf-8')
    assert not errors, errors
    assert [item['modelStep'] for item in observations] == [0, 1, 2, 3], observations
    assert resource_calls == [('resources/list', {}), ('resources/templates/list', {}),
                              ('resources/read', {'uri': document})], resource_calls
    rows = take(sdk.dc_read_view(os.fsencode(identity), b'{"op":"chat.messages","chat":"resource-chat"}'))
    assert any(row.get('content') == completion for row in rows), rows
    if durable_binary:
        reads = [row for row in rows if row.get('attachments')]
        assert len(reads) == 1 and reads[0]['role'] == 'tool'
        attachment, = reads[0]['attachments']
        response = take(sdk.dc_read_view(os.fsencode(identity), json.dumps(dict(
            op='attachments.read', chat='resource-chat', sequence=reads[0]['sequence'],
            attachmentID=attachment['id'], canonicalHash=attachment['canonicalHash'])).encode()))
        payload = response['text'].encode() if attachment['format'] == 'text' else base64.b64decode(
            response['dataURL'].split(',', 1)[1], validate=True)
        assert payload == b'\x01\x02\x03'
        print('PASS approved native MCP resource payload is durable and readable at its own receipt')
    print('PASS exact resource-only wire operations, attributed tool projections, binary metadata and persisted reply')
