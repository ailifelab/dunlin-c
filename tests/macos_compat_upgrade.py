"""以两套已签名应用的真实兼容资源验证原包的显式修复与资料隔离；只接触临时目录。"""
import ctypes as C
import hashlib
import json
import os
from pathlib import Path
import shutil
import sqlite3
import sys
import tempfile
from contextlib import closing

from macos_pinned_dsh_install import check_package, pins

THEME = 'dsh-catppuccin'
MANAGER = 'dsh-project-manager'
PACKAGES = {THEME, MANAGER}
MARK = 'PRIVATE-BOARD-857'
STAMP = '2026-12-31T02:03:05.000Z'


def content():
    group = dict(id='g20261231', name=MARK, collapsed=False, repos=[], links=[],
                 statuses=[dict(id='research', name='调研')], updatedAt=STAMP)
    card = dict(id='c12345678', g=group['id'], col='research', order=0, t='验收卡片',
                links=[], tasks=[], repos=[], updatedAt=STAMP)
    return dict(version=1, groups=[group], cards=[card], sessions=[])


def main(lib, previous, current, packages):
    assert sys.platform == 'darwin' and __debug__
    os.umask(0o077)
    node = Path(shutil.which('node')).resolve(strict=True)
    assert (previous/'assets.json').read_bytes() != (current/'assets.json').read_bytes()
    api = C.CDLL(str(lib))
    ptr = C.c_void_p
    for name,args,ret in [('dc_open',[C.c_char_p],ptr), ('dc_close',[ptr],None),
                          ('dc_extensions_call',[ptr,C.c_char_p,ptr],ptr), ('dc_free',[ptr],None)]:
        fn = getattr(api,name)
        fn.argtypes,fn.restype = args,ret
    trees = {}
    for pin in pins():
        if pin['name'] in PACKAGES:
            p = packages/'published'/(pin['name']+'-'+pin['version'])
            check_package(pin, packages/'packages', p)
            trees[pin['name']] = p
    assert set(trees) == PACKAGES
    with tempfile.TemporaryDirectory(prefix='mac-upgrade-profile-') as tmp:
        root = Path(tmp).resolve()
        for name in ['HOME','CFFIXED_USER_HOME','XDG_CONFIG_HOME','XDG_DATA_HOME','XDG_CACHE_HOME']:
            os.environ[name] = str(root)
        data = root/'state'
        data.mkdir(mode=0o700)

        def call(operation, **fields):
            raw = json.dumps(dict(fields, op=operation), ensure_ascii=False).encode()
            result = api.dc_extensions_call(store,raw,None)
            assert result
            try:
                return json.loads(C.string_at(result))
            finally:
                api.dc_free(result)

        def good(operation, **fields):
            result = call(operation, **fields)
            assert result['ok'],(operation,result)
            return result['data']

        def reject(operation, reason, **fields):
            result = call(operation, **fields)
            assert not result['ok'] and result['error']==reason,(reason,result)

        store = api.dc_open(os.fsencode(data))
        assert store
        try:
            good('extensions.assets', path=str(previous))
            assert good('compat.enable', node=str(node))['healthy']
            for name,p in trees.items():
                installed = good('extensions.import',path=str(p))
                item, = (r for r in installed if r['package']==name)
                assert not item['enabled'] and not item['active']
            good('extensions.quiesce')
        finally:
            api.dc_close(store)

        profile = data/'Compatibility/dsh/.dsh'
        manager = profile/MANAGER
        hub = manager/'hub'
        groups = hub/'groups'
        one = groups/'g20261231'
        for p in (one/'repos',hub/'repos'):
            p.mkdir(parents=True,exist_ok=True,mode=0o700)
        for p in (one/'AGENTS.md',hub/'AGENTS.md'):
            p.write_text(MARK)
        board,events,skin = manager/'board.json',manager/'events.jsonl',profile/'catppuccin-state.json'
        board.write_text(json.dumps(content()))
        events.write_text(json.dumps(dict(at=STAMP,actor='user',kind='group/create'))+'\n')
        skin.write_text(json.dumps(dict(skin='catppuccin-mocha')))
        expected = {p:p.read_bytes() for p in (board,events,skin)}
        retained = {p:p.read_bytes() for p in (one/'AGENTS.md',hub/'AGENTS.md')}
        with closing(sqlite3.connect((data/'conversations.sqlite').as_uri()+'?mode=ro',uri=True)) as db:
            source = Path(db.execute('select path from extension_versions where package=?',(THEME,)).fetchone()[0])
        assert source.resolve().parent == data/'extension-store'
        store = api.dc_open(os.fsencode(data))
        assert store
        try:
            good('extensions.assets',path=str(current))
            failure = good('extensions.restore')
            assert 'compatibility_saved_identity_changed' in failure['errors'] and not good('compat.status')['healthy']
            params = dict(repair=True,node=str(node))
            reject('compat.switch','compatibility_switch_review_required',**params)
            print('PASS changed assets require review. Saved bindings cannot start implicitly.',flush=True)

            def blocked():
                reject('compat.plan','compatibility_profile_unsupported',**params)
                assert not good('compat.transitions') and not good('compat.status')['healthy']

            preview = good('compat.plan',**params)
            assert MARK not in json.dumps(preview)
            plan = preview['workerProfile']
            assert {x['sha256'] for x in plan['files']} >= {hashlib.sha256(x).hexdigest() for x in expected.values()}
            assert len([x for x in plan['retainedFiles'] if x['package']==MANAGER])==2
            print('PASS exact plugin data and private instructions identified without exposing contents',flush=True)
            full = dict(version=1, skin='catppuccin-latte',
                        glass=dict(enabled=True,mode='compat',blur=21,frost=72,brightness=90))
            for obj in [dict(skin=None),full]:
                skin.write_text(json.dumps(obj))
                assert good('compat.plan',**params)['review']!=preview['review']
            for obj in [dict(full,external='/absolute'),dict(full,glass=dict(full['glass'],blur=41)),
                        dict(full,glass=dict(full['glass'],enabled=1)),dict(full,version=True)]:
                skin.write_text(json.dumps(obj))
                blocked()
            skin.write_bytes(expected[skin])
            for obj in [dict(at=STAMP,actor='user',kind='card/add',path='/foreign'),
                        dict(at=STAMP,actor=1,kind='move'),{},dict(at=STAMP,actor='user',kind='')]:
                events.write_text(json.dumps(obj)+'\n')
                blocked()
            events.write_bytes(expected[events].rstrip())
            blocked()
            events.write_bytes(expected[events])
            enhanced=content()
            enhanced['repoHistory']=[]
            entry=enhanced['cards'][0]
            entry.update(archivedAt=STAMP, pending=False, notes='单独保存', files=[], webLinks=[],
                         noteItems=[dict(t='校对',v=MARK,pin=True,off=False)],
                         tasks=[dict(id='t-401',text='读数',done=True,note=MARK,links=[],files=[],created=STAMP,
                                     subs=[dict(id='t-402',text='核对',done=True)])])
            board.write_text(json.dumps(enhanced))
            proof=good('compat.plan',**params)
            assert proof['review']!=preview['review'] and MARK not in json.dumps(proof)
            for target,key,value in [(entry,'files',[dict(path='/external')]),(entry,'opaque',True),
                (entry['tasks'][0],'sess','outside'),(entry['tasks'][0],'files',['f1']),
                (entry['tasks'][0]['subs'][0],'subs',[dict(text='三级',done=False)]),
                (entry['tasks'][0]['subs'][0],'id','t-401'),(entry['noteItems'][0],'url','untrusted')]:
                original=target.copy()
                target[key]=value
                board.write_text(json.dumps(enhanced))
                blocked()
                target.clear()
                target.update(original)
            board.unlink()
            blocked()
            board.write_bytes(expected[board])
            print('PASS complete themes, task trees and note metadata preserved, references and malformed events rejected')
            for extra in (profile/'other',manager/'unexpected',groups/'foreign',one/'note',one/'repos/r',hub/'repos/new'):
                extra.touch()
                blocked()
                extra.unlink()
            for path in (skin,board,events,one/'AGENTS.md'):
                path.chmod(0o644)
                blocked()
                path.chmod(0o600)
                held = root/'holding'
                path.rename(held)
                path.symlink_to(held)
                blocked()
                path.unlink()
                os.link(held,path)
                blocked()
                path.unlink()
                held.rename(path)
            for directory in (groups,one,one/'repos'):
                held = root/'holding'
                directory.rename(held)
                directory.symlink_to(held,target_is_directory=True)
                blocked()
                directory.unlink()
                held.rename(directory)
            for path in (skin,board,events):
                path.write_bytes(b'x'*1048577)
                blocked()
                path.write_bytes(b'{')
                blocked()
                path.write_bytes(expected[path])
            print('PASS unknown files, private repository entries, permissions, symlink/hardlink, size and syntax rejected')
            for changed in ('unsafe-id','repos','connections','wrong-version','dangling-card','duplicate'):
                payload = content()
                if changed=='unsafe-id':
                    payload['groups'][0]['id']='../escape'
                elif changed=='repos':
                    payload['groups'][0]['repos']=[dict(path=str(root))]
                elif changed=='connections':
                    payload['sessions']=[dict(id='foreign-session')]
                elif changed=='wrong-version':
                    payload['version']=2
                elif changed=='dangling-card':
                    payload['cards'][0]['g']='gunknown'
                elif changed=='duplicate':
                    payload['groups'].append(payload['groups'][0])
                board.write_text(json.dumps(payload))
                blocked()
            board.write_bytes(expected[board])
            skin.write_text('{"skin":"not-a-theme"}')
            blocked()
            skin.write_bytes(expected[skin])
            code=source/'lib/index.js'
            original=code.read_bytes()
            code.write_bytes(original+b'\n')
            blocked()
            code.write_bytes(original)
            assert not (root/'escape').exists()
            print('PASS foreign data, invalid schema, invalid references, unknown theme and modified installed package rejected')
            for path in [*expected,*retained]:
                original = path.read_bytes()
                path.write_bytes(original+(b' ' if path!=events else original))
                reject('compat.switch','compatibility_switch_plan_changed',review=preview['review'],**params)
                path.write_bytes(original)
            assert not good('compat.transitions') and not good('compat.status')['healthy']
            print('PASS stale file snapshots rejected without publication')
            live = good('compat.plan',**params)
            assert live==preview
            result=good('compat.switch',review=live['review'],**params)
            assert result['healthy']
            report, = good('compat.transitions')
            assert report['state']=='published' and report['oldStopped']
            new = data/'Compatibility/profiles'/str(report['id'])/'.dsh'
            for p,blob in expected.items():
                z = new/p.relative_to(profile)
                assert z.read_bytes()==p.read_bytes()==blob and not z.samefile(p)
                assert z.stat().st_mode & 0o777 == 0o600
            for p,blob in retained.items():
                assert p.read_bytes()==blob and not (new/p.relative_to(profile)).exists()
            reject('compat.switch','compatibility_repair_state_changed',review=live['review'],**params)
            assert len(good('compat.transitions'))==1
            assert not any(it['enabled'] or it['active'] for it in good('extensions.list'))
            print('PASS separate profile, exact bytes, no copied instructions, original intact, no replay or implicit activation')
        finally:
            api.dc_close(store)


if __name__=='__main__':
    main(*(Path(v).resolve(strict=True) for v in sys.argv[1:]))
