"""Actual C permission fallback, explicit overrides, cold reopen and data-root isolation."""
import ctypes as C
import json
import os
from pathlib import Path
import sys
import tempfile
from desktop_skill_draft_management import SDK

sdk = SDK(Path(sys.argv[1]).resolve())
with tempfile.TemporaryDirectory(prefix='dunlin-permission-default-') as temporary:
    root = Path(temporary); work = root/'work'; work.mkdir()
    alpha, beta = root/'alpha', root/'beta'
    for state in (alpha, beta): state.mkdir(mode=0o700)
    def save(state, value):
        (state/'settings.json').write_text(json.dumps(value))
    def open_chat(state, chat):
        store = sdk.lib.dc_open(os.fsencode(state)); assert store
        assert sdk.lib.dc_add_chat(store, chat.encode(), chat.encode(), os.fsencode(work))
        return store
    def mode(store, chat): return sdk.get(store, 'permissions.get', chat=chat)['mode']
    store = open_chat(alpha, 'old')
    assert mode(store, 'old') == 'request'
    for invalid in ({}, {'general':[]}, {'general':{'defaultPermissionMode':True}},
                    {'general':{'defaultPermissionMode':'full-access\0request'}},
                    {'general':{'defaultPermissionMode':'invalid'}}):
        save(alpha, invalid); assert mode(store, 'old') == 'request'
    save(alpha, {'general':{'defaultPermissionMode':'agent'}})
    assert sdk.lib.dc_add_chat(store, b'inherited', b'inherited', os.fsencode(work))
    assert mode(store, 'inherited') == 'agent'
    sdk.get(store, 'permissions.set', chat='inherited', mode='request')
    save(alpha, {'general':{'defaultPermissionMode':'full-access'}})
    assert mode(store, 'inherited') == 'request'
    assert sdk.lib.dc_add_chat(store, b'full', b'full', os.fsencode(work))
    assert mode(store, 'full') == 'full-access'
    sdk.lib.dc_close(store)
    other = open_chat(beta, 'other'); assert mode(other, 'other') == 'request'; sdk.lib.dc_close(other)
    store = sdk.lib.dc_open(os.fsencode(alpha)); assert store
    assert mode(store, 'inherited') == 'request' and mode(store, 'full') == 'full-access'
    save(beta, {'general':{'defaultPermissionMode':'full-access'}})
    (alpha/'settings.json').unlink(); (alpha/'settings.json').symlink_to(beta/'settings.json')
    assert mode(store, 'old') == 'request' and mode(store, 'inherited') == 'request'
    sdk.lib.dc_close(store)
print('PASS actual C: old/invalid defaults fail closed; agent/full inheritance; explicit request override; cold reopen and separate roots; symlink rejected. Native UI persistence is a separate check.')
