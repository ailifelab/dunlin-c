"""Exercise the native collaboration window with only synthesized state, offline."""
from contextlib import closing
import ctypes as C
import json
import os
from pathlib import Path
import sqlite3
import subprocess
import sys
import tempfile

from desktop_fixture_sqlite import connect
from desktop_skill_draft_management import SDK


def seed(sdk, data, project):
    catalog = sdk.lib.dc_identity_open(os.fsencode(data))
    assert catalog
    try:
        reply = sdk.take(sdk.lib.dc_identity_request(catalog, b'{"op":"list"}'))
        assert reply['ok'], reply
        identity = Path(next(row['directory'] for row in reply['data'] if row['selected']))
        assert identity.is_relative_to(data)
    finally:
        sdk.lib.dc_identity_close(catalog)
    store = sdk.lib.dc_open(os.fsencode(identity))
    assert store and sdk.lib.dc_bind_identity(store, b'local')
    try:
        models = [
            dict(id=name, name=name.capitalize() + ' model', model=name, maxOutput=256,
                 endpoint='http://127.0.0.1:1/v1', protocolName='chat', authentication='none')
            for name in ('root', 'child', 'picked')
        ]
        revision = sdk.get(store, 'config.save', revision=0, providers=[], models=models)['revision']
        sdk.get(store, 'projects.create', id='owned-fork', name='Owned Fork', path=str(project),
                model='root', policy='noTools', instructions='', context=[])
        for name, model, parent in (
            ('root', 'root', ''), ('child', 'child', 'owned-root'), ('queued', 'child', 'owned-root')
        ):
            sdk.get(store, 'agents.create', id='owned-' + name, project='owned-fork', model=model,
                    parent=parent, revision=revision, task='Owned ' + name + ' task')
    finally:
        sdk.lib.dc_close(store)

    # Seed settled task history without a server, model call, or tool dispatch.
    database = identity / 'conversations.sqlite'
    with closing(connect(database)) as db, db:
        db.create_function('dunlin_attachment_writer_v1', 0, lambda: 1)
        db.create_function('dunlin_attachment_writer_v2', 0, lambda: 1)
        for name in ('root', 'child'):
            state = dict(version=1, active=False, rounds=0, messages=[
                dict(role='user', content='Synthetic ' + name + ' question'),
                dict(role='assistant', content='Synthetic ' + name + ' answer'),
            ])
            db.execute("UPDATE chats SET state=?,title=? WHERE id=?",
                       (json.dumps(state), name.capitalize() + ' source', 'agent-owned-' + name))
            db.execute("UPDATE agent_jobs SET state='succeeded' WHERE id=?", ('owned-' + name,))
    return database


def chats(database):
    with closing(sqlite3.connect(database.as_uri() + '?mode=ro', uri=True)) as db:
        return dict(db.execute("SELECT id,state FROM chats"))


def jobs(sdk, database):
    reply = sdk.take(sdk.lib.dc_read_view(os.fsencode(database.parent),
                                         b'{"op":"agents.list","project":"owned-fork"}'))
    assert reply['ok'], reply
    return {job['id']: job for job in reply['data']}


def main():
    sdk_path, binary, stage, mode = sys.argv[1:]
    assert sys.platform == 'darwin' and mode in {'baseline', 'candidate'}
    stage, binary = Path(stage).resolve(strict=True), Path(binary).resolve(strict=True)
    root = Path(__file__).resolve().parents[1]
    assert stage.is_relative_to(root / 'build') and binary.is_relative_to(stage)
    sdk = SDK(sdk_path)
    sdk.lib.dc_bind_identity.argtypes = [C.c_void_p, C.c_char_p]
    sdk.lib.dc_bind_identity.restype = C.c_int
    sdk.lib.dc_read_view.argtypes = [C.c_char_p, C.c_char_p]
    sdk.lib.dc_read_view.restype = C.c_void_p
    with tempfile.TemporaryDirectory(prefix='owned-' + mode + '-', dir=stage) as directory:
        fixture = Path(directory)
        home, data, project = (fixture / name for name in ('home', 'data', 'project'))
        for path in (home, data, project):
            path.mkdir(mode=0o700)
        sandbox = fixture / 'offline.sb'
        sandbox.write_text('(version 1)\n(allow default)\n(deny network*)\n')
        database = seed(sdk, data, project)
        original_jobs = jobs(sdk, database)
        original_chats = chats(database)

        def launch(phase):
            subprocess.run(['/usr/bin/sandbox-exec', '-f', sandbox, binary, phase, '--data-dir', data],
                           env=dict(os.environ, HOME=str(home), CFFIXED_USER_HOME=str(home), TMPDIR=directory),
                           check=True, timeout=100)

        launch(mode)
        after = jobs(sdk, database)
        assert {key: after[key] for key in original_jobs} == original_jobs
        if mode == 'baseline':
            assert after == original_jobs and chats(database) == original_chats
            return

        branch, = (job for key, job in after.items() if key not in original_jobs)
        assert (branch['parent'], branch['forkSource'], branch['model'], branch['state']) == (
            'owned-child', 'agent-owned-child', 'picked', 'queued')
        assert branch['chat'] not in original_chats and branch['forkThrough'] == 1
        current_chats = chats(database)
        assert {key: current_chats[key] for key in original_chats} == original_chats
        assert json.loads(current_chats[branch['chat']])['messages'] == json.loads(
            original_chats['agent-owned-child'])['messages']
        launch('cold')
        assert jobs(sdk, database) == after and chats(database) == current_chats
        with closing(sqlite3.connect(database.as_uri() + '?mode=ro', uri=True)) as db:
            assert db.execute("SELECT count(*) FROM run_records").fetchone()[0] == 0
            assert db.execute("SELECT parent,through FROM extension_forks WHERE chat=?",
                              (branch['chat'],)).fetchone() == ('agent-owned-child', 1)
        assert not list(project.iterdir())
        print('PASS closed child transcript copied, original rows unchanged, cold persistence and zero runs')


if __name__ == '__main__':
    main()
