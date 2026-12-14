#!/usr/bin/env python3
"""Isolated project removal transaction and preservation checks."""
import hashlib
import json
import os
from pathlib import Path
import sys

from desktop_fixture_sqlite import connect
from desktop_skill_draft_management import SDK

sdk = SDK(Path(sys.argv[1]))
root = Path(sys.argv[2]).resolve()
root.mkdir()
data = root / 'data'
data.mkdir(mode=0o700)
work = root / 'project'
work.mkdir()
source = work / 'source.txt'
source.write_text('Original workspace content\n')
db = sdk.lib.dc_open(os.fsencode(data))
assert db

def request(op, **values):
    return sdk.request(db, op, **values)

def rows(statement):
    with connect(data / 'conversations.sqlite') as sql:
        return sql.execute(statement).fetchall()

project = sdk.get(db, 'projects.create', id='fixture-project', name='Fixture Project',
                  path=str(work), model='', instructions='', policy='ask', context=[])
for chat in [b'owned-first',b'owned-archived',b'other-chat']:
    assert sdk.lib.dc_add_chat(db,chat,b'Test project chat',os.fsencode(work))
sdk.get(db,'chats.update',id='owned-archived',field='archived',value=True)
sdk.get(db,'chats.update',id='other-chat',field='project',value='')
deletion = dict(id=project['id'],revision=project['revision'],mode='delete',confirmed=True)
before = rows('SELECT id,state FROM chats ORDER BY id')
recordings = data / 'media-recordings'
recordings.mkdir(mode=0o700)
recording = recordings / (hashlib.sha256(b'owned-recording').hexdigest()+'.dcr')
recording.write_bytes(b'owned recording fixture')
with connect(data/'conversations.sqlite') as sql:
    sql.execute("INSERT INTO media_calls(id,chat,mode,model,state,save_text) VALUES('owned-recording','owned-first','voice','','completed',0)")
    sql.execute("INSERT INTO media_recordings VALUES('owned-recording','ready',23)")
assert request('projects.remove',**dict(deletion,confirmed=False))['error']=='invalid_remove_mode'
assert request('projects.remove',**dict(deletion,revision=999))['error']=='revision_conflict'
with connect(data/'conversations.sqlite') as sql:
    sql.execute("UPDATE chats SET state=? WHERE id='owned-archived'",(json.dumps(dict(active=True,messages=[])),))
assert request('projects.remove',**deletion)['error']=='active_checkpoint'
with connect(data/'conversations.sqlite') as sql:
    sql.execute("UPDATE chats SET state=NULL WHERE id='owned-archived'")
    sql.execute("CREATE TRIGGER owned_project_abort BEFORE DELETE ON projects WHEN OLD.id='fixture-project' BEGIN SELECT RAISE(ABORT,'fixture rollback');END")
assert request('projects.remove',**deletion)['error']=='storage_error'
assert rows('SELECT id,state FROM chats ORDER BY id')==before
assert recording.read_bytes()==b'owned recording fixture'
assert rows("SELECT count(*) FROM trace_chat_epochs WHERE chat LIKE 'owned-%'")==[(2,)]
with connect(data/'conversations.sqlite') as sql:
    sql.execute('DROP TRIGGER owned_project_abort')
assert set(sdk.get(db,'projects.remove',**deletion)['deletedChats'])=={'owned-first','owned-archived'}
assert rows('SELECT id,state FROM chats ORDER BY id')==[('other-chat',None)]
assert not sdk.get(db,'projects.list')
assert rows("SELECT count(*) FROM trace_chat_epochs WHERE chat LIKE 'owned-%'")==[(0,)]
assert not recording.exists() and rows('SELECT count(*) FROM media_recording_deletions')==[(0,)]
assert source.read_text()=='Original workspace content\n'
sdk.lib.dc_close(db)
db=sdk.lib.dc_open(os.fsencode(data))
assert db and not sdk.get(db,'projects.list')
assert rows('SELECT id,state FROM chats ORDER BY id')==[('other-chat',None)]
sdk.lib.dc_close(db)
print('PASS confirmed removal is atomic, removes live-list and archived project chats, retains unrelated chats and filesystem content')
