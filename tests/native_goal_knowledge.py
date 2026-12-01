"""Resume the goal through the actual native host and observe local semantic retrieval."""
import ctypes as C
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import threading
import time

from desktop_fixture_sqlite import isolated_sqlite
from native_schedule_knowledge import FixtureServer, P, Peer, S, call, raw_result, sdk


def open_goal_dialog(controls):
    title = 'Owned goal'
    cell = controls.find(title)
    table = cell.get_parent().get_table_iface()
    assert table
    for row in range(table.get_n_rows()):
        entry = table.get_accessible_at(row, 0)
        if entry and entry.get_name() == title:
            assert table.add_row_selection(row)
            break
    else:
        raise AssertionError('Missing seeded GTK goal chat')
    deadline = time.monotonic() + 10
    while not any(node.get_name() == title and node.get_role() == controls.atspi.Role.LABEL
                  for node in controls.visible()):
        assert time.monotonic() < deadline
        time.sleep(.05)

    # GtkDialog runs a nested loop. A physical click lets older AT-SPI bridges
    # inspect the modal without an accessibility action outstanding.
    button = controls.find('目标…', action=True)
    box = button.get_component_iface().get_extents(controls.atspi.CoordType.SCREEN)
    x11, xtest = C.CDLL('libX11.so.6'), C.CDLL('libXtst.so.6')
    x11.XOpenDisplay.argtypes, x11.XOpenDisplay.restype = [S], P
    x11.XCloseDisplay.argtypes = [P]
    xtest.XTestFakeMotionEvent.argtypes = [P, C.c_int, C.c_int, C.c_int, C.c_ulong]
    xtest.XTestFakeButtonEvent.argtypes = [P, C.c_uint, C.c_int, C.c_ulong]
    display = x11.XOpenDisplay(None)
    assert display and box.width > 0 and box.height > 0, (box.x, box.y, box.width, box.height)
    try:
        assert xtest.XTestFakeMotionEvent(display, -1, box.x + box.width // 2, box.y + box.height // 2, 0)
        assert xtest.XTestFakeButtonEvent(display, 1, 1, 0)
        assert xtest.XTestFakeButtonEvent(display, 1, 0, 0)
    finally:
        x11.XCloseDisplay(display)


def exercise(root, peer, executable, platform, rag):
    identity = sdk.dc_identity_open(os.fsencode(root))
    assert identity
    try:
        owner, = (row for row in call(identity, sdk.dc_identity_request, 'list') if row['selected'])
    finally:
        sdk.dc_identity_close(identity)
    directory = Path(owner['directory'])
    work = root.parent / 'work'
    work.mkdir()
    store = sdk.dc_open(os.fsencode(directory))
    assert store and sdk.dc_bind_identity(store, owner['id'].encode())
    chat, objective = 'goal-fixture', 'Inspect the beacon'
    workspace, vector = sdk.dc_workspace_request, sdk.dc_knowledge_vector_call
    try:
        assert sdk.dc_add_chat(store, chat.encode(), b'Owned goal', os.fsencode(work))
        call(store, workspace, 'config.save', revision=0, providers=[], models=[
            dict(id='profile', name='Owned', model='wire-model', protocolName='chat',
                 endpoint=f'http://127.0.0.1:{peer.server_port}/v1', authentication='none', maxOutput=256)])
        call(store, workspace, 'chats.update', id=chat, field='model', value='profile')
        goal = call(store, workspace, 'goal.create', chat=chat, objective=objective, maxGoalRounds=1)
        call(store, workspace, 'goal.pause', chat=chat, id=goal['id'], revision=goal['revision'])
        call(store, vector, 'local.configure', enabled=True, port=peer.server_port, ipv6=False,
             wireModel='owned-embeddings', requiresBearer=False, version='r1', dimensions=2)
        call(store, sdk.dc_knowledge_call, 'knowledge.add', id='semantic', name='Harbor',
             scope='global', scopeID='', text='航灯照亮海港。')
        job = call(store, vector, 'next')
        call(store, vector, 'commit', job=job['job'], ticket=job['ticket'], vector=[1, 0])
    finally:
        sdk.dc_close(store)

    (directory / 'linux-settings.ini').write_text(f'[interface]\nrag={str(rag).lower()}\n')
    env = dict(os.environ, DUNLIN_GOAL_KNOWLEDGE_RAG=str(int(rag)), GDK_BACKEND='x11',
               NO_AT_BRIDGE='0', GTK_MODULES='gail:atk-bridge')
    with (root / 'app.log').open('w+') as log:
        process = subprocess.Popen([executable, '--data-dir', str(root)], env=env, stdout=log, stderr=log)
        try:
            if platform == 'mac':
                assert process.wait(timeout=32) == 0
            else:
                assert platform == 'gtk'
                from desktop_catalog_native_fixture import GtkCatalogControls
                controls = GtkCatalogControls(process)
                open_goal_dialog(controls)
                controls.click('恢复续跑', dialog='聊天目标')
                with isolated_sqlite.connect(directory / 'conversations.sqlite') as db:
                    deadline = time.monotonic() + 20
                    while db.execute('SELECT reason FROM chat_goal_rounds WHERE chat=?',
                                     (chat,)).fetchall() != [('round_budget',)]:
                        assert process.poll() is None and time.monotonic() < deadline
                        time.sleep(.1)
        finally:
            if process.poll() is None:
                process.terminate()
                process.wait(timeout=8)
            log.seek(0)
            print(log.read(), end='')

    assert len(peer.turns) == 1 and peer.turns[0]['model'] == 'wire-model', peer.turns
    content, = (row['content'] for row in peer.turns[0]['messages'] if row['role'] == 'user')
    store = sdk.dc_open(os.fsencode(directory))
    assert store
    try:
        goal = call(store, workspace, 'goal.get', chat=chat)
        assert goal['phase'] == 'blocked' and goal['roundsStarted'] == 1, goal
        round_, = call(store, workspace, 'goal.rounds', chat=chat)
        assert round_['round'] == 1 and round_['reason'] == 'round_budget', round_
        source = json.loads(raw_result(sdk.dc_messages(store, chat.encode())))[0]
        canonical = source['content']
        assert canonical.startswith('Continue the existing goal in round 1 of 1.')
        assert canonical.endswith('\n\n' + objective)
        with isolated_sqlite.connect(directory / 'conversations.sqlite') as db:
            stored, = db.execute('SELECT state FROM chats WHERE id=?', (chat,)).fetchone()
        marker = json.loads(stored)['messages'][0]['_dunlin_goal_round']
        assert marker == dict(id=goal['id'], revision=round_['revision'], round=1), marker
        if rag:
            assert peer.embeddings == [(None, dict(model='owned-embeddings', input=canonical,
                                                   encoding_format='float'))], peer.embeddings
            ref, = json.loads(content.splitlines()[-1])['references']
            assert ref['text'] == '航灯照亮海港。' and ref['sourceLocation']['document'] == 'semantic', ref
            assert content.startswith(canonical + '\n')
        else:
            assert not peer.embeddings and content == canonical, (peer.embeddings, content)
    finally:
        sdk.dc_close(store)
    print(f'PASS {platform} native Resume with RAG={rag}, exact goal source and single round')


if __name__ == '__main__':
    for enabled in (True, False):
        with tempfile.TemporaryDirectory(prefix='dunlin-native-goal-knowledge-') as path:
            root = Path(path) / 'fixture'
            root.mkdir(mode=0o700)
            with FixtureServer(('127.0.0.1', 0), Peer) as peer:
                peer.turns, peer.embeddings = [], []
                thread = threading.Thread(target=peer.serve_forever)
                thread.start()
                try:
                    exercise(root, peer, *sys.argv[2:], enabled)
                finally:
                    peer.shutdown()
                    thread.join()
