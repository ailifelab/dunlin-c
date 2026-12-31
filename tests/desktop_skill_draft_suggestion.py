"""Read-only automatic Skill suggestions, exact acceptance, and native settings."""
import json
import configparser
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import threading
import time

from desktop_catalog_native_fixture import GtkCatalogControls
from desktop_fixture_sqlite import isolated_sqlite
from desktop_skill_draft_management import SDK, wire
from desktop_skill_draft_proposal import Server, Peer as BasePeer


class Peer(BasePeer):
    def do_POST(self):
        request = json.loads(self.rfile.read(int(self.headers['Content-Length'])))
        self.server.requests.append(request)
        messages = request['messages']
        user = max(i for i, row in enumerate(messages) if row['role'] == 'user')
        prompt = messages[user]['content']
        receipts = [row for row in messages[user + 1:] if row['role'] == 'tool']
        assert all('OWNED_TOOL_RESULT' in row['content'] for row in receipts), request
        if prompt == 'fail' and receipts:
            self.send_error(500)
            return
        if prompt == 'pause' or (prompt != 'text-only' and not receipts):
            message = dict(role='assistant', content=None, tool_calls=[dict(
                id='owned-read-{}'.format(len(receipts)), type='function',
                function=dict(name='read', arguments='{"file_path":"owned.txt"}'))])
            finish = 'tool_calls'
        else:
            message, finish = dict(role='assistant', content='OWNED_FINAL_REPLY'), 'stop'
        body = wire(dict(choices=[dict(index=0, finish_reason=finish, message=message)]))
        self.send_response(200)
        self.send_header('Content-Type', 'application/json')
        self.send_header('Content-Length', str(len(body)))
        self.end_headers()
        self.wfile.write(body)


def profile(peer):
    return dict(id='owned', name='Owned suggestion model', model='owned', authentication='none',
                endpoint='http://127.0.0.1:{}/v1'.format(peer.server_port), protocolName='chat',
                maxOutput=256)


def add_chat(sdk, db, work, chat, title=None):
    assert sdk.lib.dc_add_chat(db, chat.encode(), (title or chat).encode(), os.fsencode(work))


def run(sdk, db, peer, chat, prompt):
    settings = wire(dict(base_url=profile(peer)['endpoint'], model='owned', protocol='chat',
                         stream=False, desktop_tools='ask', desktop_auth='none',
                         desktop_native_round_budget=prompt == 'pause',
                         **({'max_rounds': 1} if prompt == 'pause' else {})))
    return sdk.take(sdk.lib.dc_run(db, chat.encode(), settings, prompt.encode(), None))['status']


def source(sdk, db, chat):
    last = sdk.take(sdk.lib.dc_messages(db, chat.encode()))[-1]
    return dict(chat=chat, sequence=last['sequence'], sourceHash=last['sourceHash'])


def core(sdk, root, work, peer):
    first, second = root / 'first', root / 'second'
    for folder in (first, second):
        folder.mkdir(mode=0o700)
    db = sdk.lib.dc_open(os.fsencode(first))
    private = sdk.lib.dc_open(os.fsencode(second))
    assert db and private
    try:
        for chat in ('eligible', 'empty', 'failed', 'paused'):
            add_chat(sdk, db, work, chat)
        add_chat(sdk, private, work, 'eligible')
        suggest = lambda chat: sdk.get(db, 'skills.drafts.suggest', chat=chat)
        accept = lambda **candidate: sdk.request(db, 'skills.drafts.acceptSuggestion', **candidate)
        listed = lambda: sdk.get(db, 'skills.drafts.list')['items']
        assert suggest('empty') is None and suggest('foreign') is None
        assert run(sdk, db, peer, 'eligible', 'first') == 'completed'
        older = suggest('eligible')
        assert older and all(older[key] == expected for key, expected in source(sdk, db, 'eligible').items())
        assert run(sdk, db, peer, 'eligible', 'text-only') == 'completed'
        assert suggest('eligible') is None and not accept(**older)['ok']
        assert run(sdk, db, peer, 'failed', 'fail') == 'failed'
        assert run(sdk, db, peer, 'paused', 'pause') == 'round_paused'
        assert suggest('failed') is None and suggest('paused') is None
        assert run(sdk, db, peer, 'eligible', 'current') == 'completed'
        locator = source(sdk, db, 'eligible')
        latest = suggest('eligible')
        count = len(peer.requests)
        assert latest and all(latest[key] == expected for key, expected in locator.items())
        assert suggest('eligible') == latest and not listed()
        assert sdk.get(private, 'skills.drafts.suggest', chat='eligible') is None
        assert not sdk.request(private, 'skills.drafts.acceptSuggestion', **latest)['ok']
        sdk.get(db, 'chats.update', id='eligible', field='archived', value=True)
        assert suggest('eligible') is None and not accept(**latest)['ok']
        sdk.get(db, 'chats.update', id='eligible', field='archived', value=False)
        assert not accept(**dict(latest, sourceHash='0' * 64))['ok']
        assert not accept(**dict(latest, turnHash='0' * 64))['ok']
        created = accept(**latest)
        assert created['ok'], created
        draft = created['data']
        assert draft['source']['toolCalls'] == 1 and not draft['approved']
        assert draft['title'] == '' and 'OWNED_' not in json.dumps(draft)
        assert suggest('eligible') is None and not accept(**latest)['ok'] and len(listed()) == 1
        sdk.get(db, 'skills.drafts.discard', id=draft['id'], revision=draft['revision'])
        assert suggest('eligible') is None and not accept(**latest)['ok'] and not listed()
        reopened = sdk.get(db, 'skills.drafts.create', **locator)
        assert reopened['id'] == draft['id'] and not reopened['approved']
        assert sdk.lib.dc_delete_chat(db, b'eligible')
        assert suggest('eligible') is None and not accept(**latest)['ok']
        assert not sdk.get(db, 'skills.list', scope='global', scopeID='')
        assert len(peer.requests) == count, 'Skill suggestion made a provider request'
    finally:
        sdk.lib.dc_close(private)
        sdk.lib.dc_close(db)
    print('PASS local suggestion discovery, exact acceptance, suppression and source isolation')


def native(sdk, root, work, peer, backend, app, ax):
    data, home = root / 'data', root / 'home'
    for folder in (data, home):
        folder.mkdir(mode=0o700)
    catalog = sdk.lib.dc_identity_open(os.fsencode(data))
    assert catalog
    try:
        created = sdk.take(sdk.lib.dc_identity_request(catalog, wire(dict(
            op='create', id='skill-other', name='Other Skill Identity', kind='person', members=[]))))
        assert created['ok'], created
        listing = sdk.take(sdk.lib.dc_identity_request(catalog, b'{"op":"list"}'))
        owner, = (row for row in listing['data'] if row['selected'])
        other, = (row for row in listing['data'] if row['id'] == 'skill-other')
    finally:
        sdk.lib.dc_identity_close(catalog)
    state, other_state = Path(owner['directory']), Path(other['directory'])
    chat, title = 'owned-skill-source', 'Owned skill source'
    other_title = 'Other skill source'
    for directory, caption in ((state, title), (other_state, other_title)):
        db = sdk.lib.dc_open(os.fsencode(directory))
        assert db
        try:
            sdk.get(db, 'config.save', revision=0, providers=[], models=[profile(peer)])
            add_chat(sdk, db, work, chat, caption)
            sdk.get(db, 'chats.update', id=chat, field='model', value='owned')
            assert run(sdk, db, peer, chat, 'native') == 'completed'
        finally:
            sdk.lib.dc_close(db)
    count = len(peer.requests)
    def no_draft_yet():
        with isolated_sqlite.connect(state / 'conversations.sqlite') as database:
            assert database.execute('SELECT COUNT(*) FROM skill_drafts').fetchone() == (0,)
        assert len(peer.requests) == count

    env = dict(os.environ, HOME=str(home), CFFIXED_USER_HOME=str(home), XDG_CONFIG_HOME=str(root / 'config'),
               XDG_CACHE_HOME=str(root / 'cache'), XDG_DATA_HOME=str(root / 'local'),
               GDK_BACKEND='x11', NO_AT_BRIDGE='0', GTK_MODULES='gail:atk-bridge')
    with (root / 'app.log').open('w+') as log:
        process = subprocess.Popen([str(app), '--data-dir', str(data)], env=env, stdout=log, stderr=log)
        try:
            if backend == 'gtk':
                controls = GtkCatalogControls(process)
                def select_chat(caption):
                    table = controls.find(caption).get_parent().get_table_iface()
                    row, = (row for row in range(table.get_n_rows())
                            if table.get_accessible_at(row, 0).get_name() == caption)
                    assert table.add_row_selection(row)
                    controls.find('OWNED_FINAL_REPLY')

                select_chat(title)
                suggestion = '建议创建 Skill 草稿…'
                assert all(n.get_name() != suggestion for n in controls.visible())
                controls.click('设置…')
                deadline = time.monotonic() + 12
                while True:
                    switch = next((n for n in controls.visible()
                                   if n.get_name() == '建议私有 Skill 草稿'
                                   and n.get_role() == controls.atspi.Role.TOGGLE_BUTTON), None)
                    if switch:
                        break
                    assert time.monotonic() < deadline
                    time.sleep(.08)
                assert switch.do_action(0)
                controls.find(suggestion, action=True)
                no_draft_yet()
                controls.click(suggestion)
                controls.find('生成拟稿…', dialog='Skill 草稿')
                controls.click('关闭', dialog='Skill 草稿')
                assert all(n.get_name() != suggestion for n in controls.visible())
                controls.click('身份与家庭')
                controls.click('切换…')
                picker = controls.find(owner['name'], action=True, dialog='身份与家庭')
                assert picker.get_role() == controls.atspi.Role.COMBO_BOX and picker.do_action(0)
                menu = [n for n in controls.visible() if n.get_role() == controls.atspi.Role.MENU_ITEM
                        and n.get_name() == other['name']]
                assert menu and menu[-1].do_action(0)
                controls.click('切换', dialog='身份与家庭')
                select_chat(other_title)
                assert all(n.get_name() != suggestion for n in controls.visible())
            else:
                env['DUNLIN_AX_FIXTURE_APP'] = str(app.parents[2])
                def invoke(action, label, output=subprocess.DEVNULL):
                    return subprocess.run([str(ax), str(process.pid), action, label], env=env,
                                          timeout=20, stdout=output, stderr=subprocess.STDOUT).returncode

                def wait(action, label):
                    deadline = time.monotonic() + 18
                    while time.monotonic() < deadline:
                        result = invoke(action, label)
                        if result == 0:
                            return
                        assert result != 5, 'Accessibility unavailable'
                        assert process.poll() is None
                        time.sleep(.1)
                    invoke('dump', '', output=sys.stdout)
                    raise AssertionError((action, label))

                wait('press', title)
                wait('find', 'OWNED_FINAL_REPLY')
                assert invoke('find', 'chat.skillDraftSuggestion') == 2
                wait('press', 'settings.open')
                wait('press', 'settings.suggest-skill-drafts')
                wait('find', 'chat.skillDraftSuggestion')
                no_draft_yet()
                wait('press', 'chat.skillDraftSuggestion')
                wait('find', '生成拟稿…')
                wait('press', '关闭')
                assert invoke('find', 'chat.skillDraftSuggestion') == 2
                wait('press', 'settings.open')
                wait('press', '身份与家庭')
                wait('press', 'identity.switch.skill-other')
                wait('find', '当前身份：Other Skill Identity')
                wait('press', other_title)
                wait('find', 'OWNED_FINAL_REPLY')
                assert invoke('find', 'chat.skillDraftSuggestion') == 2
            assert len(peer.requests) == count
        finally:
            if process.poll() is None:
                process.terminate()
                try:
                    process.wait(timeout=8)
                except subprocess.TimeoutExpired:
                    process.kill()
                    process.wait(timeout=3)
            log.seek(0)
            print(log.read(), end='')
    db = sdk.lib.dc_open(os.fsencode(state))
    assert db
    try:
        draft, = sdk.get(db, 'skills.drafts.list')['items']
        assert draft['source']['chat'] == chat and not draft['approved']
        assert sdk.get(db, 'skills.drafts.suggest', chat=chat) is None
        assert not sdk.get(db, 'skills.list', scope='global', scopeID='')
    finally:
        sdk.lib.dc_close(db)
    if backend == 'gtk':
        prefs = configparser.ConfigParser()
        prefs.read(state / 'linux-settings.ini')
        assert prefs.getboolean('interface', 'suggest-skill-drafts')
    else:
        assert json.loads((state / 'settings.json').read_text())['general']['suggestSkillDrafts']
    other_db = sdk.lib.dc_open(os.fsencode(other_state))
    assert other_db
    try:
        assert not sdk.get(other_db, 'skills.drafts.list')['items']
        assert sdk.get(other_db, 'skills.drafts.suggest', chat=chat)
    finally:
        sdk.lib.dc_close(other_db)
    print('PASS {} setting, explicit acceptance, private editor and suppression'.format(backend))


if __name__ == '__main__':
    sdk = SDK(sys.argv[1])
    backend = sys.argv[2]
    with tempfile.TemporaryDirectory(prefix='dunlin-skill-suggestion-') as directory, Server(('127.0.0.1', 0), Peer) as peer:
        root = Path(directory)
        work = root / 'work'
        work.mkdir()
        (work / 'owned.txt').write_text('OWNED_TOOL_RESULT')
        peer.requests = []
        worker = threading.Thread(target=peer.serve_forever)
        worker.start()
        try:
            if backend == 'core':
                core(sdk, root, work, peer)
            else:
                native(sdk, root, work, peer, backend, Path(sys.argv[3]).resolve(),
                       Path(sys.argv[4]).resolve() if backend == 'macos' else None)
        finally:
            peer.shutdown()
            worker.join()
