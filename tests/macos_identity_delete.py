"""macOS identity deletion with a private catalog, never the user's application data."""
import fcntl
import os
import sys
import time
from pathlib import Path
from tempfile import TemporaryDirectory
from desktop_skill_draft_management import SDK, wire
from macos_native_skill_version_intent import open_app


def exercise(sdk, data, mode):
    lib = sdk.lib
    db = lib.dc_identity_open(os.fsencode(data))
    assert db

    def request(op, id='second', ok=True, **kw):
        result = sdk.take(lib.dc_identity_request(db, wire(dict(op=op, id=id, **kw))))
        assert result['ok'] == ok, (op, result)
        return result.get('data')

    def purge(ok=False, **kw):
        return request('purge', ok=ok, confirmName='测试甲', **kw)

    home = data / 'Identities/second'
    sample = home / 'sub/chat.txt'
    try:
        request('create', name='测试甲', kind='person', members=[])
        sample.parent.mkdir()
        sample.write_text('private')
        if mode == 'native':
            return
        outside = data / 'other'
        outside.mkdir()
        marker = outside / 'keep'
        marker.write_text('preserved')
        (home / 'external').symlink_to(outside)
        request('create', 'group', name='共享', kind='shared', members=['second'])
        request('remove', ok=False)
        request('remove', 'group')
        request('select', epoch=1)
        purge()
        request('remove', ok=False)
        request('select', 'local', epoch=2)
        purge()
        request('remove')
        request('purge', 'local', ok=False, confirmName='本机身份')
        request('purge', ok=False, confirmName='其他')
        request('purge', ok=False)
        with (home / 'desktop.lock').open('w') as lock:
            fcntl.flock(lock, fcntl.LOCK_EX)
            purge()
        saved = home.with_name('saved')
        home.rename(saved)
        home.symlink_to(outside)
        purge()
        home.unlink()
        saved.rename(home)
        assert sample.read_text() == 'private'
        request('restore')
        request('remove')
        request('restore', 'group', ok=False)
        sample.parent.chmod(0o500)
        try:
            pending = request('purge', ok=False, confirmName='测试甲')
            assert next(i for i in pending if i['id']=='second')['deletionPending']
            request('restore', ok=False)
            request('remove', ok=False)
            lib.dc_identity_close(db)
            db = lib.dc_identity_open(os.fsencode(data))
            assert db
            home.rename(saved)
            home.mkdir(mode=0o700)
            (home / 'unrelated').write_text('keep')
            purge()
            assert (home / 'unrelated').read_text() == 'keep'
            (home / 'unrelated').unlink()
            home.rmdir()
            saved.rename(home)
        finally:
            if sample.parent.exists():
                sample.parent.chmod(0o700)
        print('PASS partial deletion, reopen, blocked restore and replacement directory')
        rows = purge(True)
        assert not home.exists() and marker.read_text() == 'preserved'
        assert {i['id'] for i in rows} == {'local', 'group'}
        assert next(i for i in rows if i['id']=='group')['members'] == []
        request('restore', ok=False)
        request('restore', 'group')
        request('create', 'third', name='测试甲', kind='person', members=[])
        print('PASS guarded purge, lock, symlinks, membership, restore and name reuse')
    finally:
        lib.dc_identity_close(db)


def native(sdk, exe, ax, root, output):
    import re
    sample = root / 'data/Identities/second/sub/chat.txt'
    with open_app(exe, ax, root, output) as driver:
        def wait(label, present=True):
            until = time.monotonic() + 10
            while time.monotonic() < until:
                tree = driver('dump')
                if (label in tree) == present:
                    return tree
                time.sleep(.15)
            (output / 'last.ax').write_text(tree)
            raise AssertionError((label, present))

        def click(label):
            wait(label)
            assert driver('press', label) == '0'

        wait('settings.open')
        driver('front')
        click('settings.open')
        tree = wait('身份与家庭')
        button = re.search(r'^(\d+) AXButton .*身份与家庭', tree, re.M)
        assert button, tree[:300]
        assert driver('press', '#'+button[1]) == '0'
        assert 'identity.remove.local' not in wait('identity.remove.second')
        click('identity.remove.second')
        click('identity.restore.second')
        assert sample.read_text() == 'private'
        click('identity.remove.second')
        click('identity.purge.second')
        wait('identity.delete.name')
        assert driver('set', 'identity.delete.name', '测试乙') == '0'
        time.sleep(.3)
        driver('press', 'identity.delete.confirm')
        time.sleep(.3)
        click('identity.delete.cancel')
        wait('identity.delete.name', False)
        assert sample.read_text() == 'private'
        print('PASS remove, restore, wrong name and cancel', flush=True)
        click('identity.purge.second')
        wait('identity.delete.name')
        assert driver('set', 'identity.delete.name', '测试甲') == '0'
        time.sleep(.4)
        click('identity.delete.confirm')
        wait('identity.delete.name', False)
        assert '测试甲' not in wait('identity.purge.second', False)
        assert not (root / 'data/Identities/second').exists()
        print('PASS native confirmation and permanent deletion', flush=True)
    with open_app(exe, ax, root, output) as driver:
        wait('settings.open')
        driver('front')
        click('settings.open')
        button = re.search(r'^(\d+) AXButton .*身份与家庭', wait('身份与家庭'), re.M)
        assert button and driver('press', '#'+button[1]) == '0'
        tree = wait('identity.add')
        print([line for line in tree.splitlines() if '身份' in line], flush=True)
        # The explanatory paragraph mentions the section even when it is absent.
        assert 'identity.remove.second' not in tree and '测试甲' not in tree
        assert not any('已移除的身份' in line and '移除会保留数据' not in line
                       for line in tree.splitlines())
        assert '本机身份' in tree and not (root / 'data/Identities/second').exists()
        print('PASS native restart retains local identity only')
    db = sdk.lib.dc_identity_open(os.fsencode(root / 'data'))
    assert db
    try:
        snapshot = sdk.take(sdk.lib.dc_identity_request(db, wire(dict(op='list'))))
        assert snapshot['ok'] and [i['id'] for i in snapshot['data']] == ['local']
    finally:
        sdk.lib.dc_identity_close(db)
    print('PASS persisted catalog contains only local')


if __name__ == '__main__':
    mode = sys.argv[1]
    app, ax, output = map(lambda x: Path(x).resolve(), sys.argv[2:])
    exe = app / 'Contents/MacOS/Dunlin Copilot'
    sdk = SDK(exe.with_name('Dunlin Copilot.debug.dylib'))
    with TemporaryDirectory(dir=output) as tmp:
        root = Path(tmp)
        for item in ('home', 'data', 'tmp'):
            (root / item).mkdir(mode=0o700)
        exercise(sdk, root / 'data', mode)
        if mode == 'native':
            native(sdk, exe, ax, root, output)
