"""Exercise the native Skill sharing controls with two disposable identities."""
import json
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
from desktop_skill_draft_proposal import Server
from desktop_skill_draft_suggestion import Peer, add_chat, profile, run, source


def seed(sdk, root, work, peer):
    catalog = sdk.lib.dc_identity_open(os.fsencode(root))
    assert catalog
    try:
        created = sdk.take(sdk.lib.dc_identity_request(catalog, wire(dict(
            op='create', id='skill-recipient', name='Skill recipient', kind='person', members=[]))))
        assert created['ok'], created
        result = sdk.take(sdk.lib.dc_identity_request(catalog, b'{"op":"list"}'))
        owner, = (row for row in result['data'] if row['selected'])
        recipient, = (row for row in result['data'] if row['id'] == 'skill-recipient')
    finally:
        sdk.lib.dc_identity_close(catalog)
    db = sdk.lib.dc_open(os.fsencode(owner['directory']))
    assert db
    try:
        sdk.get(db, 'config.save', revision=0, providers=[], models=[profile(peer)])
        chat = 'private-sharing-source'
        add_chat(sdk, db, work, chat)
        assert run(sdk, db, peer, chat, 'text-only') == 'completed'
        draft = sdk.get(db, 'skills.drafts.create', **source(sdk, db, chat))
        updated = sdk.get(db, 'skills.drafts.update', id=draft['id'], revision=draft['revision'],
                          title='PRIVATE_ORIGINAL', applicability='PRIVATE_CONDITION', steps=['PRIVATE_STEP'],
                          checks=['PRIVATE_CHECK'], redactions=['PRIVATE_NOTE'])
        sdk.get(db, 'skills.drafts.approve', id=draft['id'], revision=updated['revision'])
    finally:
        sdk.lib.dc_close(db)
    db = sdk.lib.dc_open(os.fsencode(recipient['directory']))
    assert db
    try:
        add_chat(sdk, db, work, 'recipient-marker', 'Recipient identity marker')
    finally:
        sdk.lib.dc_close(db)
    return owner, recipient


PUBLIC = dict(title='Reviewed public Skill', applicability='For a documented procedure',
              steps=['Record the public result'], checks=['Verify the public result'])


def observe(predicate):
    deadline = time.monotonic() + 16
    while time.monotonic() < deadline:
        if predicate():
            return
        time.sleep(.12)
    raise AssertionError("Timed out waiting for native sharing effect")


def gtk(process, package, malformed, owner, recipient, recipient_empty, choice):
    controls = GtkCatalogControls(process)
    controls.click('设置…')
    controls.click('Skills')
    controls.click('私有草稿…')
    controls.click('查看', dialog='私有 Skill 草稿')
    controls.click('分享副本…', dialog='Skill 草稿')
    labels = ['公开名称', '公开适用条件', '公开执行步骤（每行一项）', '公开验证方式（每行一项）']
    form = '分享 Skill 副本'
    for label, value in zip(labels, [PUBLIC['title'], PUBLIC['applicability'], *PUBLIC['steps'], *PUBLIC['checks']]):
        controls.find(label, dialog=form)
        node = next(node for node in controls.visible()
                    if node.get_name() == label and node.get_editable_text_iface())
        assert not controls.atspi.Text.get_text(node, 0, -1)
        assert controls.atspi.EditableText.set_text_contents(node, value)
    controls.click('预览分享内容', dialog=form)
    controls.click('取消', dialog='审核分享内容')
    assert not package.exists()
    controls.click('预览分享内容', dialog=form)
    controls.click('确认并保存文件…', dialog='审核分享内容')

    def choose_save_destination(path, dialog):
        controls.find("保存", action=True)
        def enter():
            for node in controls.visible():
                if node.get_role() not in (controls.atspi.Role.TEXT, controls.atspi.Role.ENTRY):
                    continue
                parent = node.get_parent()
                while parent and parent.get_name() != dialog:
                    parent = parent.get_parent()
                if (parent and parent.get_name() == dialog and
                        node.get_state_set().contains(controls.atspi.StateType.EDITABLE)):
                    controls.atspi.Component.grab_focus(node)
                    if controls.atspi.EditableText.set_text_contents(node, str(path)):
                        return controls.atspi.Text.get_text(node, 0, -1) == str(path)
            return False
        observe(enter)
        controls.click("保存")

    choose_save_destination(package, '保存分享副本')
    observe(package.exists)
    controls.click('关闭', dialog='Skill 草稿')
    controls.click('关闭', dialog='私有 Skill 草稿')
    controls.click('身份与家庭')
    controls.click('切换…')
    picker = controls.find(owner['name'], action=True, dialog='身份与家庭')
    assert picker.get_role() == controls.atspi.Role.COMBO_BOX and picker.do_action(0)
    menu = [n for n in controls.visible() if n.get_role() == controls.atspi.Role.MENU_ITEM
            and n.get_name() == recipient['name']]
    assert menu and menu[-1].do_action(0)
    controls.click('切换', dialog='身份与家庭')
    controls.find('Recipient identity marker')
    controls.click('设置…')
    controls.click('Skills')
    for path, decision in ((malformed, None), (package, '取消'), (package, '确认导入')):
        choice.write_text(str(path))
        controls.click('导入分享副本…')
        if decision:
            controls.click(decision, dialog='审核分享的 Skill')
        else:
            controls.find('分享文件格式无效、内容已变化或超过 64 KiB。')
        if decision != '确认导入':
            assert recipient_empty()
    controls.find(PUBLIC['title'])


def mac(process, path, malformed, owner, recipient, recipient_empty, helper, env):
    del owner

    def call(action, label, value=None, output=subprocess.DEVNULL):
        args = [str(helper), str(process.pid), action, label]
        if value is not None:
            args.append(value)
        return subprocess.run(args, env=env, timeout=18, stdout=output, stderr=subprocess.STDOUT).returncode

    def wait(action, label, value=None):
        def try_action():
            result = call(action, label, value)
            assert result != 5, 'Accessibility unavailable'
            assert process.poll() is None, process.returncode
            return result == 0
        try:
            observe(try_action)
        except AssertionError:
            call('dump', '', output=sys.stdout)
            raise AssertionError((action, label))

    press = lambda label: wait('press', label)
    press('settings.open')
    press('Skills')
    press('skills.privateDrafts')
    press('查看')
    press('skills.share')
    for key, value in PUBLIC.items():
        wait('type', 'skills.share.' + key, value if isinstance(value, str) else '\n'.join(value))
    press('预览分享内容')
    press('返回修改')
    assert not path.exists()
    press('预览分享内容')
    press('确认并保存文件…')
    wait('go', 'OKButton', str(path.parent))
    wait('find', path.parent.name)
    press('OKButton')
    observe(path.exists)
    press('关闭')
    press('完成')
    press('身份与家庭')
    press('identity.switch.' + recipient['id'])
    wait('find', '当前身份：' + recipient['name'])
    press('Skills')
    for file, decision in ((malformed, None), (path, '取消'), (path, '确认导入')):
        press('skills.importShared')
        wait('go', 'OKButton', str(file))
        press('OKButton')
        if decision:
            press(decision)
        if decision != '确认导入':
            assert recipient_empty()
    wait('find', PUBLIC['title'])


def main(sdk, backend, app, helper):
    with tempfile.TemporaryDirectory(prefix='dunlin-native-skill-share-') as directory, Server(('127.0.0.1', 0), Peer) as peer:
        root = Path(directory)
        data, home, work = [root / name for name in ('data', 'home', 'work')]
        for folder in (data, home, work):
            folder.mkdir(mode=0o700)
        destination = home
        if backend == 'macos':
            destination = home / 'dunlin-owned-share-destination'
            destination.mkdir(mode=0o700)
        package = destination / 'dunlin-shared-skill.json'
        malformed = destination / 'malformed-skill.json'
        malformed.write_text(' ' * 65_537)
        peer.requests = []
        thread = threading.Thread(target=peer.serve_forever, daemon=True)
        thread.start()
        try:
            owner, recipient = seed(sdk, data, work, peer)
            def recipient_empty():
                database = isolated_sqlite.connect(Path(recipient['directory'])/'conversations.sqlite')
                try:
                    return database.execute('SELECT COUNT(*) FROM skill_versions').fetchone() == (0,)
                finally:
                    database.close()

            def registry():
                database = sdk.lib.dc_open(os.fsencode(recipient['directory']))
                assert database
                try:
                    return sdk.get(database, 'skills.list', scope='global', scopeID='')
                finally:
                    sdk.lib.dc_close(database)
            count = len(peer.requests)
            env = dict(os.environ, HOME=str(home), CFFIXED_USER_HOME=str(home), XDG_CONFIG_HOME=str(root/'config'),
                       XDG_CACHE_HOME=str(root/'cache'), XDG_DATA_HOME=str(root/'local'),
                       GDK_BACKEND='x11', NO_AT_BRIDGE='0', GTK_MODULES='gail:atk-bridge',
                       DUNLIN_AX_FIXTURE_APP=str(app.parents[2]))
            choice = root / 'chooser-selection'
            if backend == 'gtk':
                assert helper and helper.is_file()
                env.update(LD_PRELOAD=str(helper), DUNLIN_TEST_SHARE_CHOOSER=str(choice))
            with (root/'app.log').open('w+') as log:
                process = subprocess.Popen([str(app), '--data-dir', str(data)], cwd=home, env=env, stdout=log, stderr=log)
                try:
                    if backend == 'gtk':
                        gtk(process, package, malformed, owner, recipient, recipient_empty, choice)
                    else:
                        mac(process, package, malformed, owner, recipient, recipient_empty, helper, env)
                finally:
                    if process.poll() is None:
                        process.terminate()
                        try:
                            process.wait(timeout=7)
                        except subprocess.TimeoutExpired:
                            process.kill()
                            process.wait(timeout=4)
                    log.seek(0)
                    print(log.read(), end='')
            exported = json.loads(package.read_text())
            assert exported['content'] == PUBLIC and set(exported) == {'format', 'content', 'digest'}
            [installed] = registry()
            assert installed['package'] == PUBLIC['title'] and not installed['enabled']
            assert installed['selected']['digest'] == exported['digest']
            assert count == len(peer.requests)
        finally:
            peer.shutdown()
            thread.join()


if __name__ == '__main__':
    main(SDK(sys.argv[1]), sys.argv[2], Path(sys.argv[3]).resolve(),
         Path(sys.argv[4]).resolve() if len(sys.argv) > 4 else None)
    print('PASS native Skill file export and reviewed disabled import across identities')
