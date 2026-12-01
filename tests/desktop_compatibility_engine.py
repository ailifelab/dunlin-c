"""Reviewed DSH engine transitions using disposable copies of the fixed Node."""
import ctypes as C
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

from desktop_catalog_native_fixture import GtkCatalogControls
from desktop_fixture_sqlite import isolated_sqlite
from desktop_skill_draft_management import SDK, wire


P, S = C.c_void_p, C.c_char_p
Event = C.CFUNCTYPE(None, P, S, S)
Cancel = C.CFUNCTYPE(C.c_int, P)


class Hooks(C.Structure):
    _fields_ = [('user', P), ('event', Event), ('approve', P), ('cancelled', Cancel)]


def engine_copy(node, folder):
    binary = folder/'bin'/'node'
    binary.parent.mkdir(parents=True)
    shutil.copy2(str(node), str(binary))
    binary.chmod(0o700)
    libraries = node.parent.parent/'lib'
    if sys.platform == 'darwin' and libraries.is_dir():
        (folder/'lib').symlink_to(libraries, target_is_directory=True)
    return binary


def digest(path):
    hash = hashlib.sha256()
    with path.open('rb') as source:
        for block in iter(lambda: source.read(65536), b''):
            hash.update(block)
    return hash.hexdigest()


def replace_engine(source, target):
    stage = target.with_name('replacement')
    shutil.copy2(str(source), str(stage))
    os.replace(str(stage), str(target))


class Fixture:
    def __init__(self, sdk, root, state, assets, node):
        self.sdk, self.assets, self.state = sdk, assets, state
        self.old = engine_copy(node, root/'old')
        self.new = engine_copy(node, root/'new')
        self.invalid = root/'unusable-node'
        self.invalid.write_text('#!/bin/sh\nexit 42\n')
        self.invalid.chmod(0o700)
        glibc = os.environ.get('DUNLIN_TEST_GLIBC_DEB')
        if glibc:
            compatibility = state/'Compatibility'
            compatibility.mkdir(mode=0o700)
            (compatibility/'dsh').mkdir(mode=0o700)
            archive = compatibility/'dsh'/Path(glibc).name
            shutil.copyfile(glibc, str(archive))
            archive.chmod(0o600)
        self.db = None
        self.open()

    def open(self):
        self.db = self.sdk.lib.dc_open(os.fsencode(self.state))
        assert self.db
        self.good('extensions.assets',path=str(self.assets))

    def close(self):
        if self.db:
            self.sdk.lib.dc_close(self.db)
            self.db = None

    def call(self, op, hooks=None, **fields):
        return self.sdk.take(self.sdk.lib.dc_extensions_call(self.db, wire(dict(op=op,**fields)),hooks))

    def good(self, op, **fields):
        result = self.call(op,**fields)
        assert result['ok'],(op,result)
        return result['data']

    def bad(self, op, error=None, **fields):
        result = self.call(op,**fields)
        assert not result['ok'] and (error is None or result['error']==error),(op,error,result)
        return result['error']

    def plan(self, target=None, rollback=None):
        fields = dict(rollback=rollback) if rollback is not None else dict(node=str(target))
        return self.good('compat.plan',**fields)

    def switch_args(self, plan):
        fields = dict(rollback=plan['rollback']) if 'rollback' in plan else dict(node=plan['target']['path'])
        return dict(fields,review=plan['review'])

    def status(self):
        return self.good('compat.status')

    def prepare(self):
        self.initial = self.good('compat.enable',node=str(self.old))
        assert self.initial['healthy'] and self.initial['node']==str(self.old),self.initial

    def install(self, root, profile=False, engine='0.2.1-rc.3', package='engine-owned', data_schema=None):
        plugin = root/'plugin'
        plugin.mkdir()
        manifest = dict(protocol='dunlin.extension',major=1,kind='plugin',packageId=package,
                        displayName='Owned engine test',version='1.0.0',
                        engines=dict(dunlin='desktop@1',host='node-dsh',dsh=engine),
                        entry='index.ts',capabilities=['trusted-full-host'],
                        requires=['dunlin.contributions@1'],dependencies=[])
        entry = (
            "export const name='owned'; export const inject=['dunlin'];"
            "export function apply(ctx){ctx.dunlin.registerCommand(ctx,'observe',"
            "(args)=>({text:'old engine still alive '+args.marker}));}")
        if data_schema:
            manifest['clientDataSchema'] = data_schema
            manifest['client'] = dict(format='dsh-lazy-cjs@1', entry='client.js', slots=['dunlin.workbench'])
            (plugin/'client.js').write_text(
                "globalThis.__ModuleLoader__.load({id:'owned',factory:()=>({apply(){}})})")
        if engine == '0.2.1-rc.4':
            entry = (
                "import { Session } from '@deepseek-ai/dsh-session';"
                "if (typeof Session !== 'function') throw Error('missing published DSH session SDK');"
            ) + entry
        if profile:
            manifest['compatibilityData'] = 'dunlin.plugin-state.v1'
            entry = """
import { mkdirSync, readFileSync, writeFileSync } from 'node:fs';
import { join } from 'node:path';
export const name = 'owned';
export const inject = ['dunlin'];
export function apply(ctx) {
  ctx.dunlin.registerCommand(ctx, 'profile', args => {
    const home = process.env.DSH_HOME;
    const folder = join(home, 'engine-owned');
    const file = join(folder, 'state.json');
    if (args.value) {
      mkdirSync(folder, { recursive: true, mode: 0o700 });
      writeFileSync(file, JSON.stringify({protocol:'dunlin.plugin-state', major:1, data:args.value}),
                    { mode: 0o600 });
    }
    return {home, data:JSON.parse(readFileSync(file, 'utf8')).data};
  });
}
"""
        (plugin/'dunlin.json').write_bytes(wire(manifest))
        (plugin/'index.ts').write_text(entry)
        record, = [row for row in self.good('extensions.import',path=str(plugin)) if row['package']==package]
        self.reference = {key:record[key] for key in ('source','package','version')}
        bound = self.good('extensions.bind',enabled=True,config={'owned':'PRIVATE_CONFIG'},
                          acceptHostPermissions=True,**self.reference)
        row, = [row for row in bound if row['package']==package]
        assert row['active'],row

    def call_plugin(self, marker):
        run = self.good('extensions.command',source=self.reference['source'],package=self.reference['package'],
                        command='observe',arguments={'marker':marker})
        assert run['data']['text']=='old engine still alive '+marker,run


def verify(fixture, root):
    f = fixture
    assert not f.status()['enabled']
    f.prepare()
    f.install(root)
    f.call_plugin('initial')
    plan = f.plan(f.new)
    assert plan['current']['path']==str(f.old) and plan['target']['path']==str(f.new),plan
    assert plan['current']['sha256']==digest(f.old) and plan['target']['sha256']==digest(f.new)
    assert plan['current']['assetSha256']==digest(f.assets/'assets.json')
    assert plan['target']['engine']=='0.2.1-rc.3'
    affected, = plan['affected']
    assert affected['package']=='engine-owned' and affected['instance'] and len(affected['configSha256'])==64
    assert 'PRIVATE_CONFIG' not in json.dumps(plan)
    assert not f.good('compat.transitions')
    assert plan==f.plan(f.new)
    f.bad('compat.enable','compatibility_switch_review_required',node=str(f.new),confirmUpgrade=True)
    f.bad('compat.switch','compatibility_switch_review_required',node=str(f.new))
    f.bad('compat.switch','compatibility_switch_plan_changed',node=str(f.new),review='f'*64)
    with f.new.open('ab') as stream:
        stream.write(b'owned digest change')
    f.bad('compat.switch','compatibility_switch_plan_changed',**f.switch_args(plan))
    replace_engine(f.old,f.new)
    f.call_plugin('stale plan')
    rejected = f.plan(f.invalid)
    f.bad('compat.switch',**f.switch_args(rejected))
    log, = f.good('compat.transitions')
    assert log['state']=='failed' and not log['oldStopped'] and not log['rollbackAvailable'],log
    assert f.status()['generation']==f.initial['generation']
    f.call_plugin('failed target')

    cancelled = []
    @Event
    def observe(_, name, detail):
        if name==b'compat.phase' and detail==b'starting':
            cancelled.append(True)

    @Cancel
    def stop(_):
        return bool(cancelled)

    hooks = Hooks(None,observe,None,stop)
    f.bad('compat.switch','cancelled',hooks=C.byref(hooks),**f.switch_args(plan))
    assert cancelled
    log = f.good('compat.transitions')
    assert log[0]['state']=='cancelled' and not log[0]['oldStopped'],log
    f.call_plugin('cancelled target')

    with isolated_sqlite.connect(str(f.state/'conversations.sqlite')) as owner:
        owner.execute("""CREATE TRIGGER no_review_receipt BEFORE INSERT ON compatibility_engine_transitions
                      BEGIN SELECT RAISE(ABORT, 'owned receipt fault'); END""")
        owner.commit()
        f.bad('compat.switch','compatibility_switch_receipt_unavailable',**f.switch_args(plan))
        f.call_plugin('no claimed switch')
        owner.execute('DROP TRIGGER no_review_receipt')
        owner.commit()
        publication = f.good('compat.switch',**f.switch_args(plan))
        assert publication['node']==str(f.new) and publication['generation']==f.initial['generation']+1,publication
        assert not f.good('extensions.list')[0]['enabled']
        receipt = f.good('compat.transitions')[0]
        assert receipt['state']=='published' and receipt['oldStopped'] and receipt['rollbackAvailable'],receipt
        rollback = f.plan(rollback=receipt['id'])
        assert rollback['target']==plan['current'] and not rollback['affected']
        f.bad('compat.switch','compatibility_switch_plan_changed',rollback=receipt['id'],review=plan['review'])
        recovered = f.good('compat.switch',**f.switch_args(rollback))
        assert recovered['node']==str(f.old) and recovered['generation']==publication['generation']+1,recovered
        f.bad('compat.plan','compatibility_rollback_unavailable',rollback=receipt['id'])
        assert f.good('compat.transitions')[0]['plan']['rollback']==receipt['id']

    # A changed saved executable is refused at cold restore. The reviewed
    # path is still available when the exact bytes are restored.
    f.close()
    with f.old.open('ab') as stream:
        stream.write(b'cold restore mutation')
    f.open()
    restore = f.good('extensions.restore')
    assert not f.status()['healthy'] and 'compatibility_saved_identity_changed' in restore['errors'],restore
    replace_engine(f.new,f.old)
    restored = f.good('extensions.restore')
    assert restored['failed']==0,restored
    assert f.status()['healthy']

    f.good('extensions.bind',enabled=True,acceptHostPermissions=True,**f.reference)
    plan = f.plan(f.new)
    with isolated_sqlite.connect(str(f.state/'conversations.sqlite')) as owner:
        owner.execute("""CREATE TRIGGER refuse_target_publication BEFORE UPDATE OF generation ON compatibility_environment
                      BEGIN SELECT RAISE(ABORT, 'owned publication fault'); END""")
        owner.execute("""CREATE TRIGGER refuse_uncertain_receipt BEFORE UPDATE OF state ON compatibility_engine_transitions
                      WHEN NEW.state='unknown' BEGIN SELECT RAISE(ABORT, 'owned receipt fault'); END""")
        owner.commit()
        f.bad('compat.switch','compatibility_transition_unknown',**f.switch_args(plan))
        owner.execute('DROP TRIGGER refuse_target_publication')
        owner.execute('DROP TRIGGER refuse_uncertain_receipt')
        owner.commit()
    receipt = f.good('compat.transitions')[0]
    assert receipt['state']=='stopped' and receipt['oldStopped'] and not receipt['rollbackAvailable'],receipt
    assert not f.status()['enabled']
    f.close()
    f.open()
    assert f.good('extensions.restore')['restored']==0 and not f.status()['healthy']
    resolved = f.good('compat.transitions')[0]
    assert resolved['id']==receipt['id'] and resolved['oldStopped'],resolved
    assert resolved['state']=='unknown' and resolved['error']=='compatibility_transition_interrupted',resolved
    print('PASS exact Node and manifest review, real binding impact, pre-effect cancel/failure preservation, rollback and unknown receipt recovery')


def check_native(fixture, root, mode, executable, log, base):
    f = fixture
    f.prepare()
    f.install(root)
    staged_digest = None
    if mode == 'macos-staged':
        staged = stage_assets(f, root)
        staged_digest = digest(staged / 'assets.json')
        assert register_assets(f, staged, staged_digest) == 1
    f.close()
    home = root/'home'
    home.mkdir(mode=0o700)
    environment = dict(os.environ, HOME=str(home), XDG_CONFIG_HOME=str(root/'config'),
                       XDG_CACHE_HOME=str(root/'cache'), XDG_DATA_HOME=str(root/'local'),
                       GDK_BACKEND='x11', NO_AT_BRIDGE='0', GTK_MODULES='gail:atk-bridge')
    command = [str(executable),'--data-dir',str(base)]
    if mode.startswith('macos'):
        command.extend(('--assets',str(f.assets),'--candidate',str(f.old if staged_digest else f.new)))
        if staged_digest:
            command.extend(('--asset-digest', staged_digest))
    with log.open('wb') as output:
        process = subprocess.Popen(command,env=environment,stdout=output,stderr=output)
        try:
            if mode.startswith('macos'):
                assert process.wait(timeout=90)==0
            else:
                controls = GtkCatalogControls(process)
                controls.click('设置…')
                controls.click('DSH 兼容环境')
                path_dialog = '选择目标兼容引擎'
                review_dialog = '审核兼容引擎切换'
                history_dialog = '兼容引擎切换记录'

                def review():
                    controls.click('审核切换…')
                    entry = controls.find('目标 Node 路径',dialog=path_dialog)
                    assert entry.get_editable_text_iface().set_text_contents(str(f.new))
                    controls.click('查看切换方案',dialog=path_dialog)
                    controls.find('确认切换',dialog=review_dialog)
                    controls.find('engine-owned · 1.0.0',dialog=review_dialog)
                    controls.find('保留供回退的客户端资料',dialog=review_dialog)
                    controls.find('复制到独立环境的资料文件',dialog=review_dialog)

                review()
                controls.click('取消',dialog=review_dialog)
                controls.find(str(f.old))
                controls.click('切换记录')
                controls.find('暂无切换记录',dialog=history_dialog)
                controls.click('关闭',dialog=history_dialog)
                review()
                controls.click('确认切换',dialog=review_dialog)
                controls.find(str(f.new))
                controls.click('切换记录')
                controls.find('已切换',dialog=history_dialog)
                controls.find('原引擎已确认停止',dialog=history_dialog)
                controls.click('恢复此前引擎…',dialog=history_dialog)
                controls.click('确认恢复',dialog='审核恢复此前引擎')
                controls.find(str(f.old))
        finally:
            if process.poll() is None:
                process.terminate()
                try:
                    process.wait(timeout=10)
                except subprocess.TimeoutExpired:
                    process.kill()
                    process.wait(timeout=10)
    f.open()
    receipts = f.good('compat.transitions')
    assert len(receipts)==2 and all(r['state']=='published' for r in receipts),receipts
    assert receipts[0]['plan']['rollback']==receipts[1]['id']
    assert receipts[0]['plan']['target']['path']==str(f.old)
    if staged_digest:
        assert receipts[1]['plan']['target']['assetDigest'] == staged_digest
        assert receipts[0]['plan']['target']['assets'] == str(f.assets)
    assert not f.good('extensions.list')[0]['enabled']
    print('PASS {} confirms an exact engine change, records old exit and separately confirms rollback'.format(mode))


def verify_starting_asset_change(f, root, member):
    f.prepare()
    f.install(root)
    plan = f.plan(f.new)
    changed = []
    original = member.read_bytes()

    @Event
    def observe(_, name, detail):
        if name == b'compat.phase' and detail == b'starting':
            member.write_bytes(original + b'\n')
            changed.append(True)

    hooks = Hooks(None, observe, None, Cancel())
    try:
        f.bad('compat.switch', 'compatibility_assets_changed', hooks=C.byref(hooks),
              **f.switch_args(plan))
    finally:
        member.write_bytes(original)
    assert changed
    receipt, = f.good('compat.transitions')
    assert receipt['state'] == 'failed' and not receipt['oldStopped'], receipt
    assert f.status()['generation'] == f.initial['generation']
    f.call_plugin('asset rejected during start')
    f.bad('compat.plan', 'compatibility_assets_selection_unsupported',
          node=str(f.new), assets=str(f.assets))
    f.bad('compat.switch', 'compatibility_assets_selection_unsupported',
          assets=str(f.assets), **f.switch_args(plan))
    assert f.good('compat.transitions') == [receipt]
    switched = f.good('compat.switch', **f.switch_args(plan))
    assert switched['generation'] == f.initial['generation'] + 1
    print('PASS launch refused after asset changed, preserved old worker, and accepted clean review:', member.name)


def stage_assets(f, root):
    staged = root / 'staged'
    shutil.copytree(f.assets, staged)
    manifest = staged / 'assets.json'
    data = json.loads(manifest.read_text())
    changed = staged / 'web' / 'pin.json'
    changed.write_bytes(changed.read_bytes() + b'\n')
    member, = [item for item in data['files'] if item['path'] == 'web/pin.json']
    member['sha256'] = digest(changed)
    manifest.write_bytes(wire(data))
    return staged


def register_assets(f, staged, expected):
    register = f.sdk.lib.dc_extensions_register_compatibility_assets
    register.argtypes, register.restype = [P, S, S], C.c_int
    return register(f.db, os.fsencode(staged), expected.encode())


def verify_staged_assets(f, root):
    f.prepare()
    f.install(root)
    staged = stage_assets(f, root)
    manifest = staged / 'assets.json'
    exact = manifest.read_bytes()
    staged_digest = digest(manifest)
    target = dict(node=str(f.old), assetDigest=staged_digest)
    f.bad('compat.plan', 'compatibility_candidate_identity_unavailable', **target)

    assert register_assets(f, staged, '0' * 64) == 0
    assert register_assets(f, staged, staged_digest) == 1
    assert register_assets(f, staged, staged_digest) == 1
    plan = f.good('compat.plan', **target)
    assert plan['current']['path'] == plan['target']['path'] == str(f.old)
    assert plan['current']['assets'] == str(f.assets)
    assert plan['target']['assets'] == str(staged)
    assert plan['target']['assetSha256'] == plan['target']['assetDigest'] == staged_digest
    assert not f.good('compat.transitions')
    f.call_plugin('before staged switch')

    manifest.write_bytes(exact + b'\n')
    f.bad('compat.switch', 'compatibility_candidate_identity_unavailable', review=plan['review'], **target)
    assert not f.good('compat.transitions')
    assert f.status()['generation'] == f.initial['generation']
    f.call_plugin('staged bytes rejected')
    assert register_assets(f, staged, digest(manifest)) == 0
    manifest.write_bytes(exact)
    switched = f.good('compat.switch', review=plan['review'], **target)
    assert switched['node'] == str(f.old) and switched['generation'] == f.initial['generation'] + 1
    receipt, = f.good('compat.transitions')
    assert receipt['plan'] == plan and receipt['oldStopped'] and receipt['rollbackAvailable']
    assert not f.good('extensions.list')[0]['enabled']

    f.close()
    manifest.write_bytes(exact + b'\n')
    f.open()
    refused = f.good('extensions.restore')
    assert 'compatibility_saved_identity_changed' in refused['errors'] and not f.status()['healthy'], refused
    manifest.write_bytes(exact)
    assert f.good('extensions.restore')['failed'] == 0
    assert f.status()['healthy'] and f.plan(f.new)['target']['assetDigest'] == staged_digest
    f.good('extensions.assets', path=str(root / 'missing-default'))
    assert f.plan(f.new)['current']['assets'] == str(staged)
    if sys.platform == 'darwin' or all(os.access(p, os.X_OK) for p in
            ('/usr/libexec/dunlin-scoped-exec', '/usr/bin/bwrap')):
        for name in ('dc_extensions_workflow_generation', 'dc_extensions_ptc_generation'):
            generation = getattr(f.sdk.lib, name)
            generation.argtypes, generation.restype = [P], C.c_int64
            assert generation(f.db) == f.status()['generation']
    f.bad('compat.plan', 'compatibility_rollback_unavailable', rollback=receipt['id'])
    f.good('extensions.assets', path=str(f.assets))
    rollback = f.plan(rollback=receipt['id'])
    assert rollback['current'] == plan['target'] and rollback['target'] == plan['current']
    reverted = f.good('compat.switch', **f.switch_args(rollback))
    assert reverted['healthy'] and reverted['node'] == str(f.old)
    assert f.plan(f.new)['current'] == plan['current']
    assert not f.good('extensions.list')[0]['enabled']
    print('PASS trusted asset registration, same-Node reviewed switch, exact cold restore and rollback')


def verify_client_storage(f, root, provenance=False):
    f.prepare()
    schema = 'owned-v1' if provenance else None
    f.install(root, data_schema=schema)

    def write(value):
        assert f.good('extensions.clientStorage.write', value=value, **f.reference) == value

    def read():
        return f.good('extensions.clientStorage.read', **f.reference)

    def enable():
        f.good('extensions.bind', enabled=True, config={'owned': 'PRIVATE_CONFIG'},
               acceptHostPermissions=True, **f.reference)

    original = {'draft': 'private-pre-switch'}
    target = {'draft': 'private-post-switch'}
    write({'draft': 'stale'})
    stale = f.plan(f.new)
    write(original)
    f.bad('compat.switch', 'compatibility_switch_plan_changed', **f.switch_args(stale))
    assert read() == original
    plan = f.plan(f.new)
    assert len(plan['clientStorage'][0]['sha256']) == 64
    assert 'private-pre-switch' not in json.dumps(plan)
    if provenance:
        meta, = plan['clientStorage']
        assert meta['dataSchema'] == schema and meta['dataSha256'] == meta['sha256'], meta
        with isolated_sqlite.connect(str(f.state/'conversations.sqlite')) as db:
            db.execute("UPDATE extension_client_storage SET data_schema=?", ('invalid schema',))
            db.commit()
            f.bad('compat.plan', 'compatibility_storage_review_unavailable', node=str(f.new))
            db.execute("UPDATE extension_client_storage SET data_schema=?,writer_digest=?", (schema,'f'*64))
            db.commit()
            assert f.plan(f.new)['review'] != plan['review']
            f.bad('compat.switch', 'compatibility_switch_plan_changed', **f.switch_args(plan))
            db.execute("UPDATE extension_client_storage SET writer_digest=?", (meta['writerDigest'],))
            db.commit()
            assert f.plan(f.new) == plan

    with isolated_sqlite.connect(str(f.state/'conversations.sqlite')) as db:
        db.execute("""CREATE TRIGGER fail_storage_checkpoint BEFORE INSERT ON compatibility_storage_snapshots
                      BEGIN SELECT RAISE(ABORT, 'owned checkpoint fault'); END""")
        f.bad('compat.switch', 'compatibility_storage_checkpoint_failed', **f.switch_args(plan))
        assert f.status()['generation'] == f.initial['generation'] and read() == original
        failed, = f.good('compat.transitions')
        assert failed['state'] == 'failed' and not failed['oldStopped']
        db.execute('DROP TRIGGER fail_storage_checkpoint')

    f.good('compat.switch', **f.switch_args(plan))
    switched = f.good('compat.transitions')[0]
    assert switched['state'] == 'published'
    enable()
    assert read() == original
    write(target)
    other = root/'other'
    shutil.copytree(root/'plugin', other)
    manifest = other/'dunlin.json'
    manifest.write_text(manifest.read_text().replace('engine-owned', 'engine-other'))
    installed, = [row for row in f.good('extensions.import', path=str(other))
                  if row['package'] == 'engine-other']
    other_ref = {key: installed[key] for key in ('source', 'package', 'version')}
    f.good('extensions.bind', enabled=True, config={}, acceptHostPermissions=True, **other_ref)
    unrelated = {'draft': 'belongs to another plugin'}
    f.good('extensions.clientStorage.write', value=unrelated, **other_ref)
    f.close()
    f.open()
    assert f.good('extensions.restore')['failed'] == 0
    assert read() == target

    if provenance:
        with isolated_sqlite.connect(str(f.state/'conversations.sqlite')) as db:
            db.execute("UPDATE compatibility_storage_snapshots SET data_sha256=? WHERE transition=?", ('0'*64,switched['id']))
            db.commit()
            assert not f.good('compat.transitions')[0]['rollbackAvailable']
            f.bad('compat.plan', 'compatibility_storage_recovery_unavailable', rollback=switched['id'])
            db.execute("UPDATE compatibility_storage_snapshots SET data_sha256=? WHERE transition=?",
                       (meta['dataSha256'],switched['id']))
            db.commit()
            db.execute("UPDATE compatibility_storage_snapshots SET package=? WHERE transition=?",
                       (meta['package']+'\0other-package',switched['id']))
            db.commit()
            assert not f.good('compat.transitions')[0]['rollbackAvailable']
            f.bad('compat.plan', 'compatibility_storage_recovery_unavailable', rollback=switched['id'])
            db.execute("UPDATE compatibility_storage_snapshots SET package=? WHERE transition=?",
                       (meta['package'],switched['id']))
            db.commit()
    rollback = f.plan(rollback=switched['id'])
    assert len(rollback['affected']) == 2
    assert len(rollback['clientStorage']) == len(rollback['restoreClientStorage']) == 1
    assert rollback['clientStorage'][0]['sha256'] != plan['clientStorage'][0]['sha256']
    assert all(text not in json.dumps(rollback) for text in (*original.values(), *target.values()))
    f.good('compat.switch', **f.switch_args(rollback))
    enable()
    assert read() == original
    if provenance:
        with isolated_sqlite.connect(str(f.state/'conversations.sqlite')) as db:
            assert db.execute("SELECT writer_digest,data_schema,data_sha256 FROM extension_client_storage WHERE package=?",
                              (f.reference['package'],)).fetchone() == (meta['writerDigest'],schema,meta['dataSha256'])
    f.good('extensions.bind', enabled=True, config={}, acceptHostPermissions=True, **other_ref)
    assert f.good('extensions.clientStorage.read', **other_ref) == unrelated
    reverted = f.good('compat.transitions')[0]
    redo = f.plan(rollback=reverted['id'])
    f.good('compat.switch', **f.switch_args(redo))
    enable()
    assert read() == target
    if provenance:
        with isolated_sqlite.connect(str(f.state/'conversations.sqlite')) as db:
            assert db.execute("SELECT writer_digest,data_schema,data_sha256 FROM extension_client_storage WHERE package=?",
                              (f.reference['package'],)).fetchone() == (
                                  meta['writerDigest'],schema,rollback['clientStorage'][0]['dataSha256'])
    f.good('extensions.uninstall', confirm=True, **f.reference)
    with isolated_sqlite.connect(str(f.state/'conversations.sqlite')) as db:
        assert db.execute('SELECT count(*) FROM compatibility_storage_snapshots').fetchone() == (0,)
    print('PASS reviewed private client-storage snapshots, failed checkpoint, restart, rollback, redo and uninstall')


def verify_client_storage_absence(f, root):
    f.prepare()
    f.install(root)
    plan = f.plan(f.new)
    assert plan['clientStorage'][0]['sha256'] is None
    f.good('compat.switch', **f.switch_args(plan))
    receipt = f.good('compat.transitions')[0]
    f.good('extensions.bind', enabled=True, config={'owned': 'PRIVATE_CONFIG'},
           acceptHostPermissions=True, **f.reference)
    target = {'draft': 'candidate work'}
    f.good('extensions.clientStorage.write', value=target, **f.reference)
    rollback = f.plan(rollback=receipt['id'])
    assert rollback['restoreClientStorage'] == plan['clientStorage']
    with isolated_sqlite.connect(str(f.state/'conversations.sqlite')) as db:
        db.execute("""CREATE TRIGGER fail_snapshot_restore BEFORE DELETE ON extension_client_storage
                      BEGIN SELECT RAISE(ABORT, 'owned restore fault'); END""")
        if os.environ.get('DUNLIN_TEST_STORAGE_COMMIT_FAILURE'):
            f.bad('compat.switch', 'compatibility_transition_unknown', **f.switch_args(rollback))
            f.close()
            f.open()
            assert not f.status()['healthy']
            failed = f.good('compat.transitions')[0]
            assert failed['state'] == 'unknown' and not failed['rollbackAvailable'], failed
            value, = db.execute('SELECT value FROM extension_client_storage').fetchone()
            assert json.loads(value) == target
            assert db.execute('SELECT count(*) FROM compatibility_storage_snapshots').fetchone() == (2,)
            print('PASS failed rollback preserves both private checkpoints and cold start avoids replay')
            return
        db.execute('DROP TRIGGER fail_snapshot_restore')
        f.good('compat.switch', **f.switch_args(rollback))
        assert db.execute('SELECT count(*) FROM extension_client_storage').fetchone() == (0,)
    print('PASS reviewed rollback restores absent storage without inventing an empty value')


def verify_worker_profile(f, root):
    f.prepare()
    f.install(root, profile=True)

    def data(value=None):
        return f.good('extensions.command', command='profile', arguments={'value':value},
                      **f.reference)['data']

    def enable():
        f.good('extensions.bind', enabled=True, config={}, acceptHostPermissions=True, **f.reference)

    source = data('first-private-value')
    legacy = Path(source['home'])
    stale = f.plan(f.new)
    data('reviewed-private-value')
    f.bad('compat.switch', 'compatibility_switch_plan_changed', **f.switch_args(stale))
    extra = legacy/'unknown'
    extra.touch()
    f.bad('compat.plan', 'compatibility_profile_unsupported', node=str(f.new))
    extra.unlink()
    path = legacy/'engine-owned'/'state.json'
    original = path.read_bytes()
    path.unlink()
    outside = root/'outside.json'
    outside.write_bytes(original)
    path.symlink_to(outside)
    f.bad('compat.plan', 'compatibility_profile_unsupported', node=str(f.new))
    path.unlink()
    path.write_bytes(original)
    path.chmod(0o600)
    assert f.good('compat.detect', node=str(f.old))['action'] == 'reuse'
    assert not list(f.state.glob('.dsh-detect.*'))
    assert path.read_bytes() == original
    derived = 'native-' + '1'*64
    sessions = legacy/'sessions'
    sessions.mkdir(mode=0o700, exist_ok=True)
    (sessions/'native-a').mkdir(mode=0o700)
    f.bad('compat.plan', 'compatibility_profile_unsupported', node=str(f.new))
    (sessions/'native-a').rename(sessions/derived)
    (sessions/derived/'projection').write_text('rebuilt from C history')
    plan = f.plan(f.new)
    assert 'reviewed-private-value' not in json.dumps(plan)
    stopping = []

    @Event
    def observe(_, name, detail):
        if name == b'compat.phase' and detail == b'starting':
            stopping.append(True)

    @Cancel
    def cancel(_):
        return bool(stopping)

    f.bad('compat.switch', 'cancelled', hooks=C.byref(Hooks(None, observe, None, cancel)),
          **f.switch_args(plan))
    profiles = f.state/'Compatibility'/'profiles'
    assert not list(profiles.iterdir())
    assert data()['home'] == source['home'] and path.read_bytes() == original
    f.good('compat.switch', **f.switch_args(plan))
    receipt = f.good('compat.transitions')[0]
    assert receipt['oldStopped']
    enable()
    target = data()
    assert target['home'] != source['home'] and target['data'] == 'reviewed-private-value'
    assert not (Path(target['home'])/'sessions'/derived).exists()
    data('target-private-value')
    assert path.read_bytes() == original
    f.close()
    target_home = Path(target['home'])
    retained = target_home.with_name('.dsh-retained')
    target_home.rename(retained)
    other_home = root/'substituted-home'
    other_home.mkdir(mode=0o700)
    target_home.symlink_to(other_home, target_is_directory=True)
    f.open()
    assert 'compatibility_profile_unavailable' in f.good('extensions.restore')['errors']
    assert not list(other_home.iterdir())
    f.close()
    target_home.unlink()
    retained.rename(target_home)
    f.open()
    assert not f.good('extensions.restore')['failed']
    assert data() == dict(home=target['home'],data='target-private-value')
    f.good('compat.disable')
    f.good('compat.enable')
    assert not f.good('extensions.restore')['failed']
    assert data() == dict(home=target['home'],data='target-private-value')
    path.write_bytes(original+b' ')
    f.bad('compat.plan', 'compatibility_profile_recovery_unavailable', rollback=receipt['id'])
    path.write_bytes(original)
    rollback = f.plan(rollback=receipt['id'])
    if os.environ.get('DUNLIN_TEST_PROFILE_COMMIT_FAILURE'):
        with isolated_sqlite.connect(str(f.state/'conversations.sqlite')) as db:
            selected, = db.execute('SELECT profile FROM compatibility_worker_profile').fetchone()
            db.execute("""CREATE TRIGGER fail_profile_publish BEFORE UPDATE ON compatibility_worker_profile
                          BEGIN SELECT RAISE(ABORT,'owned profile fault'); END""")
            f.bad('compat.switch', 'compatibility_transition_unknown', **f.switch_args(rollback))
            f.close()
            f.open()
            assert not f.status()['healthy']
            assert db.execute('SELECT profile FROM compatibility_worker_profile').fetchone() == (selected,)
            failed = f.good('compat.transitions')[0]
            assert failed['state'] == 'unknown' and failed['oldStopped']
            assert (profiles/str(failed['id'])/'.dsh'/'engine-owned'/'state.json').read_bytes() == original
            assert json.loads((Path(target['home'])/'engine-owned'/'state.json').read_bytes())['data']=='target-private-value'
        print('PASS failed profile publication preserves both homes and cold start does not replay')
        return
    f.good('compat.switch', **f.switch_args(rollback))
    enable()
    restored = data()
    assert restored['home'] not in (source['home'],target['home'])
    assert restored['data'] == 'reviewed-private-value'
    assert json.loads((Path(target['home'])/'engine-owned'/'state.json').read_bytes())['data']=='target-private-value'
    print('PASS real plugin file migration, independent worker homes, stale review refusal and cold rollback')


def main():
    sdk = SDK(sys.argv[1])
    sdk.lib.dc_extensions_call.argtypes, sdk.lib.dc_extensions_call.restype = [P,S,C.POINTER(Hooks)],P
    assets,node = (Path(name).resolve() for name in sys.argv[2:4])
    mode = sys.argv[4]
    with tempfile.TemporaryDirectory(prefix='dunlin-engine-review-') as path:
        root = Path(path)
        if mode == 'starting-asset-change':
            owned_assets = root / 'assets'
            shutil.copytree(assets, owned_assets)
            assets = owned_assets
        base = root/'state'
        base.mkdir(mode=0o700)
        state = base
        if mode in ('gtk','macos','macos-staged'):
            identities = sdk.lib.dc_identity_open(os.fsencode(base))
            assert identities
            try:
                listing = sdk.take(sdk.lib.dc_identity_request(identities,b'{"op":"list"}'))
                assert listing['ok'],listing
                selected, = [item for item in listing['data'] if item['selected']]
                state = Path(selected['directory'])
            finally:
                sdk.lib.dc_identity_close(identities)
        f = Fixture(sdk,root,state,assets,node)
        try:
            if mode=='baseline':
                f.prepare()
                code = f.bad('compat.plan',node=str(f.new))
                assert code=='unsupported_extension_operation',code
                print('Observed previous healthy engine has no review operation')
            elif mode=='api':
                verify(f,root)
            elif mode=='staged-assets':
                verify_staged_assets(f, root)
            elif mode=='client-storage':
                verify_client_storage(f, root)
            elif mode=='client-storage-provenance':
                verify_client_storage(f, root, provenance=True)
            elif mode=='client-storage-absence':
                verify_client_storage_absence(f, root)
            elif mode=='worker-profile':
                verify_worker_profile(f, root)
            elif mode=='starting-asset-change':
                relative = sys.argv[5]
                assert relative in ('assets.json', 'web/pin.json')
                if relative != 'assets.json':
                    manifest = json.loads((assets / 'assets.json').read_text())
                    assert any(row['path'] == relative for row in manifest['files'])
                verify_starting_asset_change(f, root, assets / relative)
            else:
                assert mode in ('gtk','macos','macos-staged')
                check_native(f,root,mode,Path(sys.argv[5]).resolve(),Path(sys.argv[6]).resolve(),base)
        finally:
            f.close()


if __name__=='__main__':
    main()
