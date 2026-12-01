"""Switch a production GTK owner between test identities through its real controls."""
from contextlib import ExitStack
import http.server
import json
import os
from pathlib import Path
import socket
import subprocess
import sys
import tempfile
import threading
import time

from desktop_plan_review import ModelServer
from desktop_skill_draft_management import SDK, wire


class Peer(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        body = json.loads(self.rfile.read(int(self.headers['Content-Length'])))
        user = next(row['content'] for row in reversed(body['messages']) if row['role'] == 'user')
        self.server.requests.append((body['model'], user))
        held = self.server.gates.get(user)
        if held:
            started, release = held
            started.set()
            release.wait(20)
        finish = dict(index=0, finish_reason='stop')
        if body.get('stream'):
            finish['delta'] = dict(role='assistant', content='OWNED_IDENTITY_REPLY')
            response = b'data: ' + wire(dict(choices=[finish])) + b'\n\ndata: [DONE]\n\n'
            kind = 'text/event-stream'
        else:
            finish['message'] = dict(role='assistant', content='OWNED_IDENTITY_REPLY')
            response = wire(dict(choices=[finish]))
            kind = 'application/json'
        self.send_response(200)
        self.send_header('Content-Type', kind)
        self.send_header('Content-Length', str(len(response)))
        self.end_headers()
        try:
            self.wfile.write(response)
        except (BrokenPipeError, ConnectionResetError):
            assert held


def seed(sdk, root, endpoint):
    catalog = sdk.lib.dc_identity_open(os.fsencode(root))
    assert catalog
    try:
        result = sdk.take(sdk.lib.dc_identity_request(catalog, wire(dict(
            op='create', id='fixture-b', name='Fixture B', kind='person', members=[]))))
        assert result['ok'], result
        rows = sdk.take(sdk.lib.dc_identity_request(catalog, b'{"op":"list"}'))['data']
    finally:
        sdk.lib.dc_identity_close(catalog)
    paths = {row['id']: Path(row['directory']) for row in rows}
    for label, identity in (('a', 'local'), ('b', 'fixture-b')):
        store = sdk.lib.dc_open(os.fsencode(paths[identity]))
        assert store
        try:
            route = dict(id='provider-'+label, routeID='route-'+label, name='Fixture '+label,
                         endpoint=endpoint, protocolName='chat', authentication='none')
            model = dict(id='profile-'+label, providerID=route['id'], name='Model '+label,
                         endpoint=endpoint, model='model-'+label, protocolName='chat',
                         authentication='none', maxOutput=256)
            sdk.get(store, 'config.save', revision=0, models=[model], providers=[route])
        finally:
            sdk.lib.dc_close(store)
    visible = [row['id'] for row in rows if not row.get('hidden')]
    positions = {letter: visible.index(identity) for letter, identity in
                 (('a', 'local'), ('b', 'fixture-b'))}
    return paths['local'], paths['fixture-b'], positions


def rpc(stream, method, params=None):
    stream.write(wire(dict(jsonrpc='2.0', id=1, method=method, params=params or {})) + b'\n')
    stream.flush()
    return json.loads(stream.readline())


def peer_stream(stack, descriptor):
    peer = stack.enter_context(socket.socket(socket.AF_UNIX))
    peer.settimeout(5)
    peer.connect(descriptor['socket'])
    return stack.enter_context(peer.makefile('rwb'))


def revoked(directory, descriptor, streams):
    assert not (directory/'command-server.json').exists()
    assert not (directory/'mcp-server.json').exists()
    assert not Path(descriptor['socket']).exists(), descriptor
    for connection in streams:
        try:
            assert connection.read(1) == b''
        except ConnectionResetError:
            pass


def window_driver(process, wait, positions):
    import gi
    gi.require_version('Atspi', '2.0')
    from gi.repository import Atspi

    def walk(node):
        yield node
        for index in range(node.get_child_count()):
            child = node.get_child_at_index(index)
            if child:
                yield from walk(child)

    def controls():
        desktop = Atspi.get_desktop(0)
        for index in range(desktop.get_child_count()):
            app = desktop.get_child_at_index(index)
            if app and app.get_process_id() == process.pid:
                yield from walk(app)

    def shown(role, name=None):
        return next((node for node in controls() if node.get_role() == role and
                     (name is None or node.get_name() == name) and
                     node.get_state_set().contains(Atspi.StateType.SHOWING)), None)

    def click(node):
        rect = node.get_component_iface().get_extents(Atspi.CoordType.SCREEN)
        assert rect.width > 0 and rect.height > 0
        subprocess.run(['xdotool', 'mousemove', str(rect.x + rect.width // 2),
                        str(rect.y + rect.height // 2), 'click', '1'], check=True, timeout=5)

    def key(*keys):
        subprocess.run(['xdotool', 'key', *keys], check=True, timeout=5)

    def button(name):
        return wait(name, lambda: shown(Atspi.Role.PUSH_BUTTON, name))

    def act(action):
        if action == 'close':
            key('Alt+F4')
        elif action == 'send':
            def editor():
                return next((node for node in controls() if node.get_role() == Atspi.Role.TEXT and
                             node.get_state_set().contains(Atspi.StateType.EDITABLE) and
                             node.get_state_set().contains(Atspi.StateType.SHOWING)), None)

            compose = wait('chat editor', editor)
            assert compose.get_editable_text_iface().set_text_contents('hold local chat')
            click(button('发送'))
        else:
            click(button('当前身份'))
            dialog = wait('identity dialog', lambda: shown(Atspi.Role.DIALOG, '身份与家庭'))
            combo = next(node for node in walk(dialog) if node.get_role() == Atspi.Role.COMBO_BOX)
            click(combo)
            keys = ['Down'] * positions[action[0]]
            key('Home', *keys, 'Return')
            click(button('切换'))
            if action.endswith('+'):
                click(button('停止并切换'))
            elif action.endswith('-'):
                wait('switch confirmation', lambda: shown(Atspi.Role.PUSH_BUTTON, '停止并切换'))
                click(button('取消'))
                wait('switch confirmation dismissed', lambda: not shown(Atspi.Role.PUSH_BUTTON, '停止并切换'))

    return act


def exercise(build, fixture, packaged=False):
    sdk = SDK(build/'lib/libdunlin-desktop.so.1')
    with tempfile.TemporaryDirectory(prefix='gtk-identity-') as temp, ModelServer(('127.0.0.1', 0), Peer) as model:
        folder = Path(temp)
        root = folder/'state'
        root.mkdir(mode=0o700)
        model.requests = []
        model.gates = {name: (threading.Event(), threading.Event())
                       for name in ('hold old identity', 'hold local chat')}
        thread = threading.Thread(target=model.serve_forever, daemon=True)
        identity_a, identity_b, positions = seed(sdk, root, 'http://127.0.0.1:{}/v1'.format(model.server_port))
        action = folder/'widget-action'
        env = dict(os.environ, GDK_BACKEND='x11', DUNLIN_TEST_IDENTITY_ACTION=str(action),
                   XDG_CONFIG_HOME=str(folder/'config'),
                   XDG_DATA_HOME=str(folder/'data'), XDG_CACHE_HOME=str(folder/'cache'))
        command = [str(build/'command/dunlin'), '--desktop-data', str(root)]
        thread.start()
        with (folder/'gtk.log').open('w+b') as output, ExitStack() as connections:
            process = subprocess.Popen([str(fixture), '--data-dir', str(root), '--mcp-server'],
                                       env=env, stdout=output, stderr=output)

            def fixture_action(value):
                previous = folder/'new-action'
                previous.write_text(value)
                assert not action.exists()
                previous.rename(action)

            def check(*args):
                result = subprocess.run(command+list(args), env=env, stdout=subprocess.PIPE,
                                        stderr=subprocess.PIPE, timeout=10)
                return json.loads(result.stdout) if result.stdout else {}

            def wait(label, test):
                expiry = time.monotonic() + 25
                while time.monotonic() < expiry:
                    assert process.poll() is None, (label, process.returncode)
                    result = test()
                    if result:
                        return result
                    time.sleep(.1)
                raise AssertionError('Timed out waiting for ' + label)

            def current(label):
                result = check('catalog')
                if not result.get('ok'):
                    return False
                return [row['id'] for row in result['data']['providers']] == ['provider-'+label]

            def descriptor(path):
                return json.loads((path/'command-server.json').read_text())

            def closed_record(task):
                result = check('status', task)
                return result.get('data', {}).get('state') if result.get('ok') else None

            act = window_driver(process, wait, positions) if packaged else fixture_action
            try:
                wait('first private catalog', lambda: current('a'))
                a_first = descriptor(identity_a)
                command_peer = peer_stream(connections, a_first)
                mcp_peer = peer_stream(connections, json.loads((identity_a/'mcp-server.json').read_text()))
                assert rpc(command_peer, 'dunlin/command/catalog')['result']['ok']
                assert rpc(mcp_peer, 'initialize', dict(protocolVersion='2025-11-25',
                           capabilities={}, clientInfo=dict(name='identity fixture', version='1')))['result']
                mcp_peer.write(b'{"jsonrpc":"2.0","method":"notifications/initialized"}\n')
                mcp_peer.flush()
                assert len(rpc(mcp_peer, 'tools/list')['result']['tools']) == 6

                active = check('start', 'route-a', 'model-a', 'owned-active', 'hold old identity')['data']['id']
                started, release = model.gates['hold old identity']
                assert started.wait(15)
                rejected = check('start', 'route-a', 'model-a', 'owned-competing', 'never dispatch competing turn')
                assert not rejected.get('ok') and rejected['data']['error'] == 'native_task_already_active', rejected
                if packaged:
                    before_decline = check('status', active)
                    act('b-')
                    assert descriptor(identity_a) == a_first
                    after_decline = check('status', active)
                    assert before_decline.get('data', {}).get('state') == 'running', before_decline
                    assert after_decline == before_decline, (before_decline, after_decline)
                    assert not (identity_b/'command-server.json').exists()
                    assert rpc(command_peer, 'dunlin/command/catalog')['result']['ok']
                    print('PASS declining live identity switch keeps the owner, connection and running task', flush=True)
                act("b+")
                wait('second private catalog', lambda: current('b'))
                release.set()
                revoked(identity_a, a_first, (command_peer, mcp_peer))
                assert not check('status', active).get('ok')
                assert not check('start', 'route-a', 'model-a', 'wrong identity', 'never admit').get('ok')

                b_first = descriptor(identity_b)
                assert b_first['instance'] != a_first['instance']
                b_peer = peer_stream(connections, b_first)
                assert rpc(b_peer, 'dunlin/command/catalog')['result']['ok']
                task_b = check('start', 'route-b', 'model-b', 'owned-b', 'send in second identity')['data']['id']
                wait('second task completion', lambda: closed_record(task_b) == 'completed')

                act("send")
                started, release = model.gates['hold local chat']
                assert started.wait(15)
                queued = check('start', 'route-b', 'model-b', 'owned-queued', 'never dispatch old queue')['data']['id']
                assert closed_record(queued) == 'queued'
                act("a+")
                wait('restored first identity', lambda: current('a'))
                release.set()
                revoked(identity_b, b_first, (b_peer,))
                a_second = descriptor(identity_a)
                assert a_second['instance'] != a_first['instance']
                assert closed_record(active) == 'cancelled'
                assert not check('status', queued).get('ok')
                assert not check('status', task_b).get('ok')

                act("b")
                wait('second identity reopened', lambda: current('b'))
                revoked(identity_a, a_second, ())
                assert closed_record(queued) == 'interrupted'
                assert check('start', 'route-b', 'model-b', 'owned-queued', 'never dispatch old queue')['data']['id'] == queued
                assert not check('status', active).get('ok')
                assert model.requests == [('model-a', 'hold old identity'), ('model-b', 'send in second identity'),
                                          ('model-b', 'hold local chat')], model.requests

                b_second = descriptor(identity_b)
                exiting = peer_stream(connections, b_second)
                assert rpc(exiting, 'dunlin/command/catalog')['result']['ok']
                act("close")
                assert process.wait(timeout=15) == 0
                revoked(identity_b, b_second, (exiting,))
                print('PASS GTK switches live identities, revokes Command/MCP, preserves task outcomes and closes cleanly')
            except Exception:
                output.seek(0)
                print(output.read().decode(errors='replace')[-6000:], file=sys.stderr)
                raise
            finally:
                for _, release in model.gates.values():
                    release.set()
                if process.poll() is None:
                    process.kill()
                    process.wait(timeout=5)
                model.shutdown()
                thread.join()


if __name__ == '__main__':
    exercise(*(Path(arg).resolve() for arg in sys.argv[1:3]), packaged=sys.argv[3:] == ['--installed-ui'])
