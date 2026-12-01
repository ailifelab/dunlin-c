"""Real optional worker version transitions, audit denial and explicit rollback."""
from contextlib import closing
import ctypes as C
import hashlib
import json
import os
from pathlib import Path
import sys
import tempfile

from desktop_fixture_sqlite import isolated_sqlite

sdk = C.CDLL(str(Path(sys.argv[1]).resolve()))
P, S = C.c_void_p, C.c_char_p
for name, args, result in (
    ('dc_open', [S], P), ('dc_close', [P], None), ('dc_free', [P], None),
    ('dc_extensions_call', [P, S, P], P),
):
    fn = getattr(sdk, name)
    fn.argtypes, fn.restype = args, result


def take(raw):
    assert raw
    try:
        return json.loads(C.string_at(raw))
    finally:
        sdk.dc_free(raw)


def rejected(result, code):
    assert not result['ok'] and result['error'] == code, result


def sha(text):
    return hashlib.sha256(text.encode()).hexdigest()


fixture = '''
import os
from pathlib import Path

def record(data):
    with Path({effects!r}).open('a', encoding='utf8') as out:
        out.write(data + '\\n')

def activate(api, config):
    {activate}
    api.register_command('probe', lambda _: '{{}}')
def dispose():
    record('dispose {version}')
'''

with tempfile.TemporaryDirectory(prefix='dunlin-extension-switches-') as temp:
    root = Path(temp)
    state, package = root/'state', root/'package'
    state.mkdir(mode=0o700)
    package.mkdir()
    effects = root/'actual-effects.txt'
    store = sdk.dc_open(os.fsencode(state))
    assert store

    def request(op, **fields):
        return take(sdk.dc_extensions_call(store, json.dumps(dict(op=op, **fields)).encode(), None))

    def good(op, **fields):
        value = request(op, **fields)
        assert value['ok'], value
        return value.get('data')

    def install(version, behavior=None):
        manifest = dict(protocol='dunlin.extension', major=1, kind='plugin', packageId='switch-owned',
                        displayName='Owned swap', version=version, engines={'host':'python','dunlin':'desktop@1'},
                        entry='main.py', dependencies=[], capabilities=[], requires=[])
        (package/'dunlin.json').write_text(json.dumps(manifest))
        line = behavior or 'record("activate {} " + config.get("saved", "none"))'.format(version)
        (package/'main.py').write_text(fixture.format(effects=str(effects), version=version, activate=line))
        origin = 'local:' + sha(str(package.resolve()))
        row, = (row for row in good('extensions.import', path=str(package)) if row['source'] == origin)
        version_info = next(x for x in row['versions'] if x['version']==version)
        return dict(source=row['source'],package=row['package']),version_info['digest']

    def bind(version, **fields):
        return request('extensions.bind', enabled=True, acceptHostPermissions=True, version=version,
                       **dict(reference, **fields))

    def probe():
        value, = good('extensions.list')
        return value

    def history():
        return good('extensions.switches', **reference)

    def rollback(receipt, confirmed=True):
        return request('extensions.switchRollback', transition=receipt['id'],
                       acceptHostPermissions=confirmed, **reference)

    def sql(command):
        with closing(isolated_sqlite.connect(state/'conversations.sqlite')) as db:
            db.execute(command)
            db.commit()

    def terminal(receipt, outcome, act_effect):
        assert receipt['outcome'] == outcome and receipt['previousDispose'] == 'reported'
        assert receipt['targetActivate'] == act_effect, receipt

    try:
        good('extensions.assets', path=str(Path(sys.argv[2]).resolve()))
        good('python.configure', executable=sys.executable)
        reference, old_digest = install('1.0.0')
        _, bad_digest = install('2.0.0', 'raise ValueError("owned target rejected")')
        _, crash_digest = install('3.0.0', 'os._exit(38)')
        _, good_digest = install('4.0.0')
        assert bind('1.0.0', config={'saved':'yes'})['ok']
        assert effects.read_text().splitlines() == ['activate 1.0.0 yes']
        assert history() == []

        sql("CREATE TRIGGER block_receipt BEFORE INSERT ON extension_switches BEGIN SELECT RAISE(ABORT,'owned'); END")
        rejected(bind('2.0.0'), 'extension_switch_audit_unavailable')
        assert probe()['active'] and effects.read_text().splitlines() == ['activate 1.0.0 yes']
        sql("DROP TRIGGER block_receipt")
        sql("CREATE TRIGGER block_target_start BEFORE UPDATE ON extension_switches "
            "WHEN NEW.target_activate='running' BEGIN SELECT RAISE(ABORT,'owned'); END")
        rejected(bind('2.0.0'), 'extension_switch_audit_unavailable')
        sql("DROP TRIGGER block_target_start")
        receipt = history()[0]
        terminal(receipt, 'failed', 'not_started')
        assert receipt['rollbackAvailable'] and not probe()['enabled']
        assert receipt['previousDigest'] == old_digest and receipt['targetDigest'] == bad_digest
        assert receipt['previousConfigurationHash'] == sha('{"saved":"yes"}')
        assert receipt['targetConfigurationHash'] == sha('{}') and receipt['previousInstance']
        assert effects.read_text().splitlines() == ['activate 1.0.0 yes','dispose 1.0.0']

        sdk.dc_close(store)
        store = sdk.dc_open(os.fsencode(state))
        assert store
        good('extensions.assets', path=str(Path(sys.argv[2]).resolve()))
        assert good('extensions.restore')['restored'] == 0
        assert not probe()['active'] and len(effects.read_text().splitlines()) == 2

        configuration = good('extensions.config.get', version='1.0.0', **reference)
        changed = good('extensions.config.save', version='1.0.0', config={'saved':'no'},
                       expectedHash=configuration['hash'], **reference)
        assert not history()[0]['rollbackAvailable']
        rejected(rollback(receipt), 'extension_rollback_unavailable')
        good('extensions.config.save', version='1.0.0', config={'saved':'yes'},
             expectedHash=changed['hash'], **reference)
        assert history()[0]['rollbackAvailable']
        rejected(rollback(receipt, False), 'host_permission_confirmation_required')
        assert rollback(receipt)['ok']
        assert probe()['active'] and effects.read_text().splitlines()[-1] == 'activate 1.0.0 yes'
        assert history()[0]['rollback'] == 'reported'
        rejected(rollback(receipt), 'extension_rollback_unavailable')

        rejected(bind('2.0.0'), 'extension_activation_failed')
        rejected_version = history()[0]
        terminal(rejected_version, 'failed', 'reported_failure')
        assert rejected_version['rollbackAvailable'] and not probe()['active']
        assert rollback(rejected_version)['ok']
        assert bind('4.0.0', config={'saved':'new-compatible'})['ok']
        live = history()[0]
        terminal(live, 'committed', 'reported')
        assert live['targetDigest'] == good_digest and not live['rollbackAvailable']
        assert probe()['version'] == '4.0.0' and probe()['active']

        rejected(bind('3.0.0'), 'extension_activation_failed')
        crash = history()[0]
        terminal(crash, 'unknown', 'unknown')
        assert crash['targetDigest'] == crash_digest and not crash['rollbackAvailable']
        rejected(rollback(crash), 'extension_rollback_unavailable')
        assert not probe()['enabled']
        sdk.dc_close(store)
        store = sdk.dc_open(os.fsencode(state))
        assert store
        good('extensions.assets', path=str(Path(sys.argv[2]).resolve()))
        assert good('extensions.restore')['restored'] == 0
        assert not probe()['active']
        assert len([x for x in effects.read_text().splitlines() if x.startswith('activate 4.0.0')]) == 1

        _, finish_digest = install('5.0.0', 'raise RuntimeError("owned rollback receipt fixture")')
        assert bind('1.0.0')['ok']
        rejected(bind('5.0.0'), 'extension_activation_failed')
        failed = history()[0]
        assert failed['targetDigest'] == finish_digest and failed['rollbackAvailable']
        sql("CREATE TRIGGER block_rollback_finish BEFORE UPDATE ON extension_switches"
            " WHEN NEW.rollback='reported' BEGIN SELECT RAISE(ABORT,'owned'); END")
        before = effects.read_text().splitlines().count('activate 1.0.0 yes')
        rejected(rollback(failed), 'extension_rollback_finalization_failed')
        after = effects.read_text().splitlines().count('activate 1.0.0 yes')
        assert after == before+1 and not probe()['enabled']
        sql("DROP TRIGGER block_rollback_finish")
        sdk.dc_close(store)
        store = sdk.dc_open(os.fsencode(state))
        assert store
        good('extensions.assets', path=str(Path(sys.argv[2]).resolve()))
        assert good('extensions.restore')['restored'] == 0
        assert history()[0]['rollback'] == 'unknown'
        assert not probe()['active'] and effects.read_text().splitlines().count('activate 1.0.0 yes') == after

        package = root/'removed-package'
        package.mkdir()
        reference, removed_digest = install('1.0.0')
        install('2.0.0', 'raise RuntimeError("owned missing prior fixture")')
        assert bind('1.0.0')['ok']
        rejected(bind('2.0.0'), 'extension_activation_failed')
        removed = history()[0]
        assert removed['previousDigest'] == removed_digest and removed['rollbackAvailable']
        good('extensions.uninstall', **reference)
        assert history()[0]['id'] == removed['id'] and not history()[0]['rollbackAvailable']
        rejected(rollback(removed), 'extension_rollback_unavailable')
    finally:
        if store:
            sdk.dc_close(store)
print('PASS version switching stages are durable, known rollback is explicit, and unknown activation never replays')
