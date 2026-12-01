"""Optional Python package receives byte grants only after scoped approval."""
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
if not hasattr(sdk, 'dc_extensions_call_with_resources'):
    print('FAIL desktop extension resource approval entry point missing')
    sys.exit(1)
P, S = C.c_void_p, C.c_char_p
Approve = C.CFUNCTYPE(C.c_int, P, S, S)
Cancel = C.CFUNCTYPE(C.c_int, P)


class Hooks(C.Structure):
    _fields_ = [('user', P), ('event', P), ('approve', Approve), ('cancelled', Cancel)]


class Input(C.Structure):
    _fields_ = [('bytes', P), ('size', C.c_size_t), ('ttl_ms', C.c_uint64)]


for name, arguments, result in (
    ('dc_open', [S], P), ('dc_close', [P], None), ('dc_free', [P], None),
    ('dc_extensions_call', [P, S, P], P),
    ('dc_extensions_call_with_resources', [P, S, P, C.POINTER(Input), C.c_size_t], P),
):
    fn = getattr(sdk, name)
    fn.argtypes, fn.restype = arguments, result


def take(raw):
    assert raw
    try:
        return json.loads(C.string_at(raw))
    finally:
        sdk.dc_free(raw)


@Approve
def approve(_, key, raw):
    reviews.append((key, json.loads(raw)))
    if decision == 'mutate':
        source[0] = 55
    return decision in ('allow', 'mutate', 'cancel')


@Cancel
def cancelled(_):
    return decision == 'cancel' and bool(reviews)


def no(response, code):
    assert not response['ok'] and response['error'] == code, response


plugin = '''
import hashlib
from pathlib import Path
from threading import Thread

def activate(api, _):
    previous = []
    effect = Path({effect!r})
    def describe(args):
        with effect.open('a', encoding='utf8') as stream:
            stream.write('x')
        grants = api.resources()
        if not grants:
            if previous:
                try:
                    api.read_resource(previous[0], 0, 1)
                except ValueError:
                    return {{'grants': 0, 'oldRejected': True}}
                raise AssertionError('stale grant was readable')
            return {{'grants': 0}}
        handle, length = grants[0]
        previous.append(handle)
        other_thread = []
        thread = Thread(target=lambda: other_thread.append(api.resources()))
        thread.start()
        thread.join()
        assert other_thread == [()]
        assert api.read_resource(handle, length, 10) == b''
        digest = hashlib.sha256()
        for offset in range(0, length, 98304):
            digest.update(api.read_resource(handle, offset, 98304))
        api.release_resource(handle)
        assert not api.resources()
        return {{'grants': len(grants), 'bytes': length, 'sha256': digest.hexdigest()}}
    api.register_command('describe', describe)
'''

with tempfile.TemporaryDirectory(prefix='dunlin-desktop-grants-') as temp:
    root = Path(temp)
    assets = Path(sys.argv[2]).resolve()
    private = root / 'private'
    private.mkdir(mode=0o700)
    store = sdk.dc_open(os.fsencode(private))
    assert store
    effects = {}
    decision, reviews = 'deny', []
    hooks = Hooks(None, None, approve, cancelled)
    fixture = bytes(range(256)) * 2048 + b'owned unique synthetic byte marker\x00\xff'
    source = (C.c_ubyte * len(fixture)).from_buffer_copy(fixture)
    grant = Input(C.addressof(source), len(fixture), 4500)

    def request(op, **fields):
        return take(sdk.dc_extensions_call(store, json.dumps(dict(op=op, **fields)).encode(), None))

    def good(op, **fields):
        value = request(op, **fields)
        assert value['ok'], value
        return value.get('data')

    def call(ref, approve_hook=True, **fields):
        parameters = dict(op='extensions.command', command='describe', arguments={}, **ref)
        parameters.update(fields)
        return take(sdk.dc_extensions_call_with_resources(store, json.dumps(parameters).encode(),
                    C.byref(hooks) if approve_hook else None, C.byref(grant), 1))

    def load(package, declares):
        path = root / package
        path.mkdir()
        effects[package] = effect = root / (package + '-effect')
        manifest = dict(protocol='dunlin.extension', major=1, packageId=package, version='1.0.0',
                        displayName=package, kind='plugin', engines={'dunlin': 'desktop@1', 'host': 'python'},
                        entry='main.py', capabilities=['trusted-full-host'] + (['resources.read'] if declares else []),
                        requires=[], dependencies=[])
        path.joinpath('dunlin.json').write_text(json.dumps(manifest))
        path.joinpath('main.py').write_text(plugin.format(effect=str(effect)))
        row = next(x for x in good('extensions.import', path=str(path)) if x['package'] == package)
        ref = {k: row[k] for k in ['source', 'package', 'version']}
        good('extensions.bind', **ref, enabled=True, acceptHostPermissions=True)
        return ref

    def audit():
        return isolated_sqlite.connect(private / 'conversations.sqlite')

    try:
        good('extensions.assets', path=str(assets))
        good('python.configure', executable=sys.executable)
        allowed = load('declared', True)
        undeclared = load('undeclared', False)
        no(call(undeclared), 'extension_resource_channel_unavailable')
        no(call(allowed, approve_hook=False), 'extension_resource_approval_required')
        no(call(allowed), 'extension_resource_approval_required')
        assert len(reviews) == 1 and not any(p.exists() for p in effects.values())
        reviews.clear()
        decision = 'cancel'
        no(call(allowed), 'cancelled')
        assert len(reviews) == 1 and not effects['declared'].exists()
        reviews.clear()
        decision = 'allow'
        with closing(audit()) as db:
            db.execute("CREATE TRIGGER deny_resource_receipt BEFORE INSERT ON extension_native_effects "
                       "WHEN new.method='extension.resource.read' BEGIN SELECT RAISE(ABORT,'owned'); END")
            db.commit()
            no(call(allowed), 'resource_approval_audit_unavailable')
            assert not effects['declared'].exists()
            db.execute("DROP TRIGGER deny_resource_receipt")
            db.commit()
        fake = {'owner': allowed['package'], 'handles': [{'handle': '9' * 32, 'bytes': len(fixture)}]}
        normal = good('extensions.command', command='describe', arguments={'dunlinResources': fake},
                      dunlinResources=fake, **allowed)
        assert normal['data'] == {'grants': 0}
        assert effects['declared'].read_text() == 'x'
        reviews.clear()
        decision = 'mutate'
        admitted = call(allowed)
        digest = hashlib.sha256(fixture).hexdigest()
        assert admitted['ok'] and admitted['data']['data'] == dict(grants=1, bytes=len(fixture), sha256=digest), admitted
        assert effects['declared'].read_text() == 'xx'
        assert source[0] == 55 and len(reviews) == 1
        name, review = reviews[0]
        assert name == b'extension.resource.read' and review['package'] == 'declared'
        assert review['version'] == '1.0.0' and review['instance'] and review['call']
        assert review['command'] == 'describe' and review['argumentsSha256'] == hashlib.sha256(b'{}').hexdigest()
        assert review['resources'] == [dict(sha256=digest, bytes=len(fixture), ttlMs=4500)]
        later = good('extensions.command', command='describe', arguments={}, **allowed)
        assert later['data'] == {'grants': 0, 'oldRejected': True}
        with closing(audit()) as db:
            rows = db.execute("SELECT sequence,status,args_hash FROM extension_native_effects "
                              "WHERE method='extension.resource.read' ORDER BY rowid").fetchall()
            assert [(seq, status) for seq, status, _ in rows] == [
                (0, 'denied'), (0, 'denied'), (0, 'cancelled_before_dispatch'), (0, 'approved_once')], rows
            assert all(len(hash_value) == 64 and hash_value != digest for _, _, hash_value in rows)
            assert b'owned unique synthetic byte marker' not in (private / 'conversations.sqlite').read_bytes()
            wal = private / 'conversations.sqlite-wal'
            if wal.exists():
                assert b'owned unique synthetic byte marker' not in wal.read_bytes()
        assert not effects['undeclared'].exists()
    finally:
        sdk.dc_close(store)
    store = sdk.dc_open(os.fsencode(private))
    assert store
    try:
        assert effects['declared'].read_text() == 'xxx'
        good('extensions.assets', path=str(assets))
        good('extensions.restore')
        assert effects['declared'].read_text() == 'xxx'
        assert good('extensions.command', command='describe', arguments={}, **allowed)['data'] == {'grants': 0}
    finally:
        sdk.dc_close(store)
print('PASS Python package consumes only exact reviewed bytes; approval, audit, capability, JSON isolation, owner and recovery verified')
