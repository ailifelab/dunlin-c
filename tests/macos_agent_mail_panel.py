"""Seed an isolated store and exercise the production SwiftUI collaboration view."""
import ctypes as C
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

sdk, binary, task = sys.argv[1:]
lib = C.CDLL(sdk)
P, S = C.c_void_p, C.c_char_p
for name, args, result in (
    ('dc_identity_open', [S], P),
    ('dc_identity_request', [P, S], P),
    ('dc_identity_close', [P], None),
    ('dc_open', [S], P),
    ('dc_close', [P], None),
    ('dc_bind_identity', [P, S], C.c_int),
    ('dc_workspace_request', [P, S], P),
    ('dc_add_chat', [P, S, S, S], C.c_int),
    ('dc_read_view', [S, S], P),
    ('dc_free', [P], None),
):
    function = getattr(lib, name)
    function.argtypes, function.restype = args, result


def response(raw):
    assert raw
    try:
        data = json.loads(C.string_at(raw))
    finally:
        lib.dc_free(raw)
    assert data['ok'], data
    return data['data']


with tempfile.TemporaryDirectory(prefix='owned-swiftui-mail-', dir=task) as folder:
    parent = Path(folder)
    home, data, work = (parent / name for name in ('home', 'data', 'work'))
    for directory in (home, data, work):
        directory.mkdir(mode=0o700)
    catalog = lib.dc_identity_open(os.fsencode(data))
    assert catalog
    try:
        identities = response(lib.dc_identity_request(catalog, b'{"op":"list"}'))
        identity = os.fsencode(next(row['directory'] for row in identities if row['selected']))
    finally:
        lib.dc_identity_close(catalog)
    store = lib.dc_open(identity)
    assert store and lib.dc_bind_identity(store, b'local')

    def request(**fields):
        return response(lib.dc_workspace_request(store, json.dumps(fields).encode()))

    try:
        model = dict(id='owned-model', name='Owned fixture', endpoint='http://127.0.0.1:1/v1',
                     model='fixture', protocolName='chat', maxOutput=256, authentication='none')
        request(op='config.save', revision=0, providers=[], models=[model])
        request(op='projects.create', id='owned-mail', name='Owned Mail', path=str(work),
                model='owned-model', policy='ask', instructions='', context=[])
        for chat in (b'sender', b'receiver'):
            assert lib.dc_add_chat(store, chat, chat, os.fsencode(work))
            request(op='agents.join', project='owned-mail', chat=chat.decode())
        sent = request(op='agents.send', project='owned-mail', id='owned-original', sender='sender',
                       receiver='receiver', target='next-step', text='Original through SwiftUI')
    finally:
        lib.dc_close(store)
    subprocess.run([binary, '--data-dir', str(data)],
                   env=dict(os.environ, HOME=str(home), TMPDIR=folder), check=True, timeout=100)
    rows = response(lib.dc_read_view(identity, b'{"op":"agents.messages","project":"owned-mail"}'))
    assert len(rows) == 1 and rows[0]['id'] == sent['sequence']
    assert rows[0]['text'] == 'Edited through SwiftUI' and rows[0]['state'] == 'discarded'
    print('PASS edited then cancelled mail survives a fresh store read')
