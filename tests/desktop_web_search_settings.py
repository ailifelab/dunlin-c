#!/usr/bin/env python3
"""Verify durable, credential-free Exa settings through native C owner APIs."""
import ctypes as C
import hashlib
import json
import os
from pathlib import Path
from desktop_fixture_sqlite import isolated_sqlite as sqlite3
import sys
import tempfile
import threading

import desktop_web_search
from desktop_web_search import Desktop, Model, Server, P, S, proposals, requests, tools, approvals

Load = C.CFUNCTYPE(C.c_int, P, S, S, C.POINTER(P))
Save = C.CFUNCTYPE(C.c_int, P, S, S, S)


class Vault(C.Structure):
    _fields_ = [('user', P), ('load', Load), ('save', Save)]


class Settings(C.Structure):
    _fields_ = [('revision', C.c_int64), ('enabled', C.c_int), ('pending_cleanup', C.c_int)]


owner = threading.get_ident()
key1, key2, key3 = (b'credential-only-in-vault-' + str(i).encode() for i in range(1, 4))
secrets, calls = {}, []
allow_save = True
allow_remove = True


@Load
def load(_, directory, reference, output):
    assert threading.get_ident() == desktop_web_search.owner
    calls.append(('load', directory, reference))
    # This fixture exercises the locked/unavailable native vault path with
    # a positive metadata binding. No request should reach the real Exa API.
    return 0


@Save
def save(_, directory, reference, secret):
    assert threading.get_ident() == owner
    calls.append(('save' if secret else 'remove', directory, reference))
    if secret and allow_save:
        secrets[directory, reference] = secret
        return 1
    if not secret and allow_remove:
        secrets.pop((directory, reference), None)
        return 1
    return 0


def main():
    global allow_save, allow_remove
    desktop = Desktop(sys.argv[1])
    lib = desktop.lib
    for symbol, args, result in (
        ('dc_web_search_set_vault', [P, C.POINTER(Vault)], None),
        ('dc_web_search_get_settings', [P, C.POINTER(Settings)], C.c_int),
        ('dc_web_search_save_settings', [P, C.c_int64, S], C.c_int),
    ):
        method = getattr(lib, symbol)
        method.argtypes, method.restype = args, result

    with tempfile.TemporaryDirectory(prefix='dunlin-search-settings-') as directory, Server(('127.0.0.1', 0), Model) as server:
        root = Path(directory).resolve()
        identity = root/'identity'
        other = root/'other'
        work = root/'workspace'
        for p in (identity, other, work):
            p.mkdir(mode=0o700)
        threading.Thread(target=server.serve_forever, daemon=True).start()
        config = dict(base_url=f'http://127.0.0.1:{server.server_port}/v1', model='owned',
                      protocol='chat', stream=False, desktop_tools='ask')
        vault = Vault(None, load, save)
        observer_vault = Vault(None, load, Save())

        def settings(store):
            row = Settings()
            assert lib.dc_web_search_get_settings(store, C.byref(row))
            return row.revision, row.enabled, row.pending_cleanup

        def ref(path, revision):
            digest = hashlib.sha256(os.fsencode(path)).hexdigest()
            return (os.fsencode(path), f'exa:{digest}:{revision}'.encode())

        def open_store(path, callbacks):
            store = lib.dc_open(os.fsencode(path))
            assert store
            lib.dc_web_search_set_vault(store, C.byref(callbacks))
            return store

        def run(store, chat, tool=None, **overrides):
            assert lib.dc_add_chat(store, chat.encode(), chat.encode(), os.fsencode(work))
            if tool:
                proposals[chat] = tool
            return desktop.run(store, chat, dict(config, **overrides), chat)

        store = open_store(identity, vault)
        peer = open_store(other, vault)
        worker = lib.dc_open_agent_worker(store)
        assert worker
        try:
            update = lib.dc_web_search_save_settings
            assert settings(store) == (0, 0, 0)
            assert update(worker, 0, key1) == 0 and not calls
            assert update(store, 0, b'bad\nheader') == 0 and not calls
            assert update(store, 0, key1) == 1
            assert settings(worker) == (1, 1, 0)
            assert secrets == {ref(identity, 1): key1}
            assert settings(peer) == (0, 0, 0)
            assert update(peer, 0, key2) == 1
            assert secrets[ref(other, 1)] == key2 and ref(other, 1) != ref(identity, 1)
            assert update(store, 0, key3) == 2
            assert secrets[ref(identity, 1)] == key1

            allow_save = False
            assert update(store, 1, key2) == 0
            assert settings(store) == (1, 1, 0)
            allow_save = True
            with sqlite3.connect(identity/'conversations.sqlite') as db:
                db.execute("CREATE TRIGGER reject_search_update BEFORE UPDATE ON web_search_settings "
                           "BEGIN SELECT RAISE(ABORT,'owned fixture'); END")
            assert update(store, 1, key2) == 0
            assert settings(store) == (1, 1, 0) and ref(identity, 2) not in secrets
            with sqlite3.connect(identity/'conversations.sqlite') as db:
                db.execute("DROP TRIGGER reject_search_update")
                db.execute("INSERT INTO web_search_retired VALUES(2)")
            secrets[ref(identity, 2)] = key3
            pending = settings(worker)
            assert pending == (1, 1, 1), pending
            result = run(worker, 'interrupted-save', ('web_search', {'queries': ['fixture']}))
            assert result['status'] == 'failed' and calls[-1] == ('load', *ref(identity, 1)), result

            sliced = dict(desktop_native_round_budget=True, max_rounds=1)
            assert run(worker, 'paused', ('inspect_environment', {'programs': ['sh']}), **sliced)['status'] == 'round_paused'
            assert 'web_search' in tools('paused')
            allow_remove = False
            assert update(store, 1, key2) == 1
            assert settings(worker) == (2, 1, 1)
            assert secrets[ref(identity, 1)] == key1 and secrets[ref(identity, 2)] == key2
            paused = desktop.run(worker, 'paused', dict(config, **sliced), None)
            assert paused['status'] == 'busy' and len(requests['paused']) == 1
            result = run(worker, 'locked', ('web_search', {'queries': ['fixture']}))
            assert result['status'] == 'failed' and 'credential is unavailable' in result['text'], result
            assert calls[-1] == ('load', *ref(identity, 2))
            assert approvals[-1] == ('web_search', {'queries': ['fixture']})

            allow_remove = True
            assert update(store, 2, key3) == 1
            assert settings(worker) == (3, 1, 0)
            assert secrets == {ref(other, 1): key2, ref(identity, 3): key3}
        finally:
            lib.dc_close(worker)
            lib.dc_close(store)
            lib.dc_close(peer)

        reopened = open_store(identity, observer_vault)
        try:
            assert settings(reopened) == (3, 1, 0)
            assert update(reopened, 3, None) == 0
            assert run(reopened, 'reopened')['status'] == 'completed'
            assert 'web_search' in tools('reopened')
        finally:
            lib.dc_close(reopened)
        owner_store = open_store(identity, vault)
        try:
            assert update(owner_store, 3, None) == 1
            assert settings(owner_store) == (4, 0, 0)
            assert secrets == {ref(other, 1): key2}
            assert run(owner_store, 'disabled')['status'] == 'completed'
            assert 'web_search' not in tools('disabled')
        finally:
            lib.dc_close(owner_store)
        for f in identity.glob('*.sqlite*'):
            raw = f.read_bytes()
            assert all(key not in raw for key in (key1, key2, key3)), f
        server.shutdown()
        print('PASS shared search settings: revisions, separate vault, rollback, retired cleanup, worker refresh and owner reopen')


if __name__ == '__main__':
    main()
