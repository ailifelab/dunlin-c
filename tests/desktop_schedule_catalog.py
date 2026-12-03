"""Exercise schedule catalog paging through the Desktop owner API."""
from contextlib import closing
import ctypes as C
import os
from pathlib import Path
import sys
import tempfile
import time

from desktop_skill_draft_management import SDK, wire
from desktop_fixture_sqlite import connect


def exercise(sdk, root, baseline):
    state, work = root/'state', root/'work'
    state.mkdir(mode=0o700)
    work.mkdir(mode=0o700)
    owner = sdk.lib.dc_open(os.fsencode(state))
    assert owner
    chat = 'catalog'
    target = int(time.time()) * 1000 + 86400000
    try:
        for name in (chat, 'other'):
            assert sdk.lib.dc_add_chat(owner, name.encode(), name.encode(), os.fsencode(work))
        model = dict(id='fixture', name='Fixture', model='fixture', protocolName='chat',
                     endpoint='http://127.0.0.1:1/v1', maxOutput=512, authentication='none')
        sdk.get(owner, 'config.save', revision=0, providers=[], models=[model])
        sdk.get(owner, 'chats.update', id=chat, field='model', value='fixture')

        def list_legacy():
            return sdk.get(owner, 'schedule.list', chat=chat)

        def page(**fields):
            return sdk.get(owner, 'schedule.listPage', chat=chat, **fields)

        def create(i, name=chat):
            return sdk.get(owner, 'schedule.create', chat=name, title=f'Reminder {i}',
                           prompt='Owned fixture', timing=dict(kind='at', utcMs=target))

        rows = [create(i) for i in range(64)]
        assert list_legacy() == sorted(rows, key=lambda row: row['id'])
        if not baseline:
            assert page() == {'items': list_legacy()}
        rows.append(create(64))
        create(0, 'other')
        sdk.lib.dc_close(owner)
        owner = sdk.lib.dc_open(os.fsencode(state))
        assert owner

        overflow = sdk.request(owner, 'schedule.list', chat=chat)
        assert overflow == {'ok': False, 'error': 'schedule_storage_error'}, overflow
        ordered = sorted(rows, key=lambda row: row['id'])
        if baseline:
            assert sdk.get(owner, 'schedule.get', chat=chat, id=ordered[-1]['id']) == ordered[-1]
            unpaged = sdk.request(owner, 'schedule.listPage', chat=chat)
            assert not unpaged['ok'], unpaged
            print('BASELINE reproduced: 64 equal-target rows list; after create 65 and reopen, '
                  'legacy list fails, final row is active and no page operation exists')
            return

        first = page()
        assert first['items'] == ordered[:64]
        boundary = first['items'][-1]
        cursor = {'targetMs': target, 'id': boundary['id']}
        assert first['next'] == cursor
        second = page(after=cursor)
        assert second == {'items': ordered[64:]}
        row, = second['items']
        assert page(after={'targetMs': target, 'id': row['id']}) == {'items': []}
        for bad in (None, [], {}, {'targetMs': target}, {'id': row['id'], 'targetMs': 'bad'},
                    {'id': '../invalid', 'targetMs': target}, {'id': row['id'], 'targetMs': 2**62},
                    {'id': row['id'], 'targetMs': target, 'unexpected': True}):
            result = sdk.request(owner, 'schedule.listPage', chat=chat, after=bad)
            assert result == {'ok': False, 'error': 'schedule_invalid_request'}, (bad, result)
        assert page() == first and page(after=cursor) == second
        sdk.lib.dc_read_view.argtypes = [C.c_char_p, C.c_char_p]
        sdk.lib.dc_read_view.restype = C.c_void_p
        with closing(connect(state / 'conversations.sqlite')) as writer:
            writer.execute('BEGIN IMMEDIATE')
            try:
                assert sdk.take(sdk.lib.dc_read_view(os.fsencode(state), wire(dict(
                    op='schedule.listPage', chat=chat, after=cursor)))) == {'ok': True, 'data': second}
            finally:
                writer.rollback()
        other, = sdk.get(owner, 'schedule.listPage', chat='other')['items']
        assert other['chat'] == 'other'
        print('PASS cold catalog reaches 65 tied rows exactly once with bounded pages and scoped cursors')

        edited = sdk.get(owner, 'schedule.update', chat=chat, id=row['id'], title='Updated second page',
                         revision=row['revision'], targetMs=row['targetMs'])
        assert edited['targetMs'] == target and edited['revision'] == row['revision'] + 1
        assert page(after=cursor) == {'items': [edited]}
        stale = sdk.request(owner, 'schedule.delete', chat=chat, id=row['id'], revision=row['revision'])
        assert stale == {'ok': False, 'error': 'schedule_stale'}
        cancelled = sdk.get(owner, 'schedule.delete', chat=chat, id=row['id'], revision=edited['revision'])
        assert cancelled['state'] == 'cancelled'
        assert page(after=cursor) == {'items': []}
        assert list_legacy() == ordered[:64] and page() == {'items': ordered[:64]}

        due = sdk.lib.dc_schedule_next_due
        due.argtypes, due.restype = [C.c_void_p, C.c_int64, C.c_char_p], C.c_void_p
        assert due(owner, target - 1, None) is None
        assert sdk.take(due(owner, target, None)) == {'chat': chat, 'model': 'fixture'}
        print('PASS later-page edit and cancel preserve CAS, remaining rows and due selection')
    finally:
        if owner:
            sdk.lib.dc_close(owner)


if __name__ == '__main__':
    with tempfile.TemporaryDirectory(prefix='dunlin-schedule-catalog-') as directory:
        exercise(SDK(sys.argv[1]), Path(directory), '--baseline' in sys.argv[2:])
