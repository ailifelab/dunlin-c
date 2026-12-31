"""核对 GTK 菜单的保存边界、单聊覆盖、目录事务、其它宿主和存储异常。"""
from contextlib import closing
import ctypes as C
import json
import os
from pathlib import Path
import sys
import tempfile

from desktop_fixture_sqlite import isolated_sqlite

sdk = C.CDLL(sys.argv[1])
P, S, I = C.c_void_p, C.c_char_p, C.c_int
for name, args, result in (
        ('dc_open', [S], P), ('dc_close', [P], None), ('dc_free', [P], None),
        ('dc_add_chat', [P, S, S, S], I), ('dc_add_chat_with_request_mode', [P, S, S, S], I),
        ('dc_add_chat_with_local_default', [P, S, S, S], I), ('dc_open_chat_worker', [P, S], P),
        ('dc_workspace_request', [P, S], P)):
    fn = getattr(sdk, name)
    fn.argtypes, fn.restype = args, result


def ask(op, success=True, db=None, **fields):
    raw = sdk.dc_workspace_request(db or store, json.dumps(dict(op=op, **fields)).encode())
    assert raw
    try:
        response = json.loads(C.string_at(raw))
    finally:
        sdk.dc_free(raw)
    assert response['ok'] is success, (op, response)
    return response.get('data') if success else response.get('error')


def mode(chat):
    return ask('permissions.get', chat=chat)['mode']


def default():
    return ask('permissions.default.get')['mode']


def create(chat, method=sdk.dc_add_chat_with_local_default, success=True):
    assert bool(method(store, chat.encode(), chat.encode(), os.fsencode(work))) == success


def sql(statement):
    with closing(isolated_sqlite.connect(str(state / 'conversations.sqlite'))) as db:
        db.execute(statement)
        db.commit()


with tempfile.TemporaryDirectory(prefix='dunlin-gtk-default-') as scratch:
    root = Path(scratch).resolve()
    state, work = root / 'profile', root / 'workspace'
    state.mkdir(mode=0o700)
    work.mkdir()
    store = sdk.dc_open(os.fsencode(state))
    assert store
    try:
        assert default() == 'request'
        create('a')
        create('other')
        ask('permissions.select', chat='a', mode='agent')
        assert mode('other') == 'request' and mode('a') == default() == 'agent'
        create('b')
        ask('permissions.set', chat='b', mode='request')
        assert mode('b') == 'request' and default() == 'agent'
        for invalid in (None, 'allow', 'full-access\0', 1, {}, True):
            ask('permissions.select', False, chat='b', mode=invalid)
        ask('permissions.select', False, chat='missing', mode='full-access')
        ask('permissions.default.reset', False, mode='agent')
        ask('permissions.default.get', False, chat='b')
        worker = sdk.dc_open_chat_worker(store, b'a')
        assert worker
        try:
            ask('permissions.select', False, db=worker, chat='a', mode='full-access')
            ask('permissions.default.reset', False, db=worker)
        finally:
            sdk.dc_close(worker)
        assert default() == mode('a') == 'agent' and mode('b') == 'request'
        sql("CREATE TRIGGER fail_default BEFORE INSERT ON local_chat_default BEGIN SELECT RAISE(ABORT,'fixture'); END")
        assert ask('permissions.select', False, chat='b', mode='full-access') == 'storage_error'
        assert default() == 'agent' and mode('b') == 'request'
        sql('DROP TRIGGER fail_default')
        ask('permissions.select', chat='b', mode='full-access')
        sql("CREATE TRIGGER fail_copy BEFORE INSERT ON chat_permission_modes "
            "WHEN NEW.chat='pending' BEGIN SELECT RAISE(ABORT,'fixture'); END")
        create('pending', success=False)
        assert ask('permissions.get', False, chat='pending') == 'chat_missing'
        sql('DROP TRIGGER fail_copy')
        create('pending')
        assert mode('pending') == 'full-access'
        create('command', sdk.dc_add_chat_with_request_mode)
        create('outside', sdk.dc_add_chat)
        assert mode('command') == mode('outside') == 'request'
    finally:
        sdk.dc_close(store)
    store = sdk.dc_open(os.fsencode(state))
    assert store
    try:
        assert default() == mode('b') == 'full-access'
        create('restored')
        assert mode('restored') == 'full-access'
        ask('permissions.default.reset')
        assert default() == 'request'
        assert mode('a') == 'agent' and mode('restored') == mode('b') == 'full-access'
        create('reset')
        assert mode('reset') == 'request' and not any(work.iterdir())
    finally:
        sdk.dc_close(store)
print('PASS GTK permission defaults, invalid selections, worker isolation, rollback, outside, restart and reset')
