#!/usr/bin/env python3
"""Actual facade fresh/lazy attachment regression. No provider, App or fake schema.

Caller supplies a stable SDK and owned fresh-schema child containing OWNER.
Each invocation preserves a new root and full logical DB observations. Attachment
schema is created only by an explicit real stage/queue API outside preview.
SQLite faults affect only the test's own C connection, never user application data.
"""
import argparse
import base64
import ctypes as C
import hashlib
import json
from pathlib import Path
import tempfile
import traceback

ROOT = Path(__file__).resolve().parents[1]
P, S = C.c_void_p, C.c_char_p
AUTH = C.CFUNCTYPE(C.c_int, P, C.c_int, S, S, S, S)


def encode(value):
    return json.dumps(value, ensure_ascii=False, separators=(',', ':')).encode()


def sha(raw):
    return hashlib.sha256(raw).hexdigest()


def require(condition, *details):
    if not condition:
        raise AssertionError(details)


class Fixture:
    def __init__(self, sdk, stage):
        self.root = Path(tempfile.mkdtemp(prefix='run-', dir=stage))
        self.data, self.work = self.root / 'data', self.root / 'project'
        self.data.mkdir(mode=0o700)
        self.work.mkdir()
        self.sdk, self.initial_sdk = sdk, sha(sdk.read_bytes())
        self.results, self.calls = [], []
        self.store = None
        self.lib = C.CDLL(str(sdk))
        for name, args, result in [
            ('dc_open', [S], P), ('dc_close', [P], None), ('dc_free', [P], None),
            ('dc_workspace_request', [P, S], P), ('dc_add_chat', [P, S, S, S], C.c_int),
            ('dc_attachment_stage', [P, S, S, S, S, C.c_int, P, C.c_size_t], P),
            ('sqlite3_prepare_v2', [P, S, C.c_int, C.POINTER(P), P], C.c_int),
            ('sqlite3_step', [P], C.c_int), ('sqlite3_finalize', [P], C.c_int),
            ('sqlite3_column_count', [P], C.c_int), ('sqlite3_column_type', [P, C.c_int], C.c_int),
            ('sqlite3_column_int64', [P, C.c_int], C.c_int64), ('sqlite3_column_double', [P, C.c_int], C.c_double),
            ('sqlite3_column_text', [P, C.c_int], P), ('sqlite3_column_blob', [P, C.c_int], P),
            ('sqlite3_column_bytes', [P, C.c_int], C.c_int), ('sqlite3_get_autocommit', [P], C.c_int),
            ('sqlite3_total_changes', [P], C.c_int), ('sqlite3_exec', [P, S, P, P, P], C.c_int),
            ('sqlite3_set_authorizer', [P, P, P], C.c_int)]:
            f = getattr(self.lib, name)
            f.argtypes, f.restype = args, result
        self.store = self.lib.dc_open(bytes(self.data))
        require(self.store, 'dc_open')
        # internal.h's first field; use this SDK's own SQLite symbols exclusively.
        self.db = C.cast(self.store, C.POINTER(P))[0]
        profile = dict(id='fixture', name='Fresh schema fixture',
            endpoint='http://127.0.0.1:9/v1', model='fixture-wire', protocolName='chat',
            authentication='none', maxOutput=512, contextLimit=32768,
            deploymentLimit=16384, contextBudget=8192, contextReserve=128)
        self.registry = self.ok('config.save', revision=0, models=[profile], providers=[])
        self.ok('projects.create', id='owned', name='Owned fresh schema project',
            path=str(self.work), instructions='Literal text only.', model='fixture', policy='noTools', context=[])
        self.chat('fresh')
        self.policy = dict(modelLimit=32768, deploymentLimit=16384, selectedLimit=8192,
            outputLimit=512, requestedOutput=512, reserve=128, strategy='recent',
            automatic=True, threshold=.8, retainTurns=1, summaryOutput=128)
        inputs = ['desktop/budget_preview.inc', 'tests/desktop_budget_preview_fresh_schema.py',
            'desktop/attachments.c', 'desktop/attachment_queue.c', 'include/dunlin/attachment_store.h',
            'modules/attachment_store/store.c', 'desktop/budget_preview.h', 'desktop/internal.h']
        self.write('identity.json', dict(sdk=str(sdk), sdkSHA256=self.initial_sdk,
            inputs={p: sha((ROOT / p).read_bytes()) for p in inputs}))

    def write(self, name, value):
        (self.root / name).write_bytes(encode(value) + b'\n')

    def value(self, pointer):
        require(pointer, 'NULL facade result')
        try:
            return json.loads(C.string_at(pointer))
        finally:
            self.lib.dc_free(pointer)

    def req(self, op, **fields):
        request = dict(op=op, **fields)
        result = self.value(self.lib.dc_workspace_request(self.store, encode(request)))
        self.calls.append(dict(request=request, result=result))
        self.write('calls.json', self.calls)
        return result

    def ok(self, op, **fields):
        result = self.req(op, **fields)
        require(result.get('ok') is True, result)
        return result.get('data')

    def chat(self, name):
        require(self.lib.dc_add_chat(self.store, name.encode(), name.encode(), bytes(self.work)), 'add chat')
        self.ok('chats.update', id=name, field='project', value='owned')
        self.ok('chats.update', id=name, field='model', value='fixture')

    def rows(self, sql):
        q = P()
        require(self.lib.sqlite3_prepare_v2(self.db, sql.encode(), -1, C.byref(q), None) == 0, sql)
        result = []
        try:
            while True:
                code = self.lib.sqlite3_step(q)
                if code == 101:
                    return result
                require(code == 100, sql, code)
                row = []
                for i in range(self.lib.sqlite3_column_count(q)):
                    kind = self.lib.sqlite3_column_type(q, i)
                    if kind == 5:
                        value = None
                    elif kind == 1:
                        value = self.lib.sqlite3_column_int64(q, i)
                    elif kind == 2:
                        value = self.lib.sqlite3_column_double(q, i)
                    else:
                        pointer = (self.lib.sqlite3_column_blob if kind == 4 else self.lib.sqlite3_column_text)(q, i)
                        size = self.lib.sqlite3_column_bytes(q, i)
                        raw = C.string_at(pointer, size) if size else b''
                        value = dict(blob=base64.b64encode(raw).decode()) if kind == 4 else raw.decode()
                    row.append(value)
                result.append(row)
        finally:
            self.lib.sqlite3_finalize(q)

    def sql(self, text):
        require(self.lib.sqlite3_exec(self.db, text.encode(), None, None, None) == 0, text)

    def snapshot(self):
        schema = self.rows('SELECT type,name,tbl_name,sql FROM sqlite_master ORDER BY type,name')
        tables = {}
        for name, in self.rows("SELECT name FROM sqlite_master WHERE type='table' ORDER BY name"):
            tables[name] = sorted(self.rows('SELECT * FROM "' + name.replace('"', '""') + '"'), key=encode)
        files = {str(p.relative_to(self.root)): sha(p.read_bytes())
                 for folder in (self.data, self.work) for p in sorted(folder.rglob('*'))
                 if p.is_file() and not p.name.startswith('conversations.sqlite')}
        return dict(schema=schema, tables=tables, files=files,
            queryOnly=self.rows('PRAGMA query_only'), schemaVersion=self.rows('PRAGMA schema_version'),
            autocommit=self.lib.sqlite3_get_autocommit(self.db), totalChanges=self.lib.sqlite3_total_changes(self.db))

    def preview(self, name, chat='fresh', available=True, reason=None, deny=None):
        before = self.snapshot()
        self.write(name + '-before.json', before)
        denied = []
        @AUTH
        def authorizer(_, action, table, column, database, trigger):
            if action == 20 and table and table.decode() in deny:
                denied.append([action, table.decode(), column.decode() if column else None])
                return 1
            return 0
        if deny:
            require(self.lib.sqlite3_set_authorizer(self.db, C.cast(authorizer, P), None) == 0)
        try:
            result = self.req('context.preview', chat=chat, model='fixture', revision=self.registry['revision'],
                input='Owned text-only draft 中文。', context=self.policy, projectContext=[],
                knowledge=dict(memory=False, rag=False), ptcOnly=False, inboxAutoTurn=False)
        finally:
            if deny:
                require(self.lib.sqlite3_set_authorizer(self.db, None, None) == 0)
        after = self.snapshot()
        self.write(name + '-after.json', after)
        self.write(name + '-result.json', dict(result=result, denied=denied))
        require(before == after, 'preview mutated state', name)
        data = result.get('data', {})
        require(result.get('ok') is True and data.get('available') is available, name, result)
        if available:
            require(data['minimumWindow'] == data['protectedInput'] + data['outputReserve'] + data['protocolReserve'] + 1, data)
        else:
            require(isinstance(data.get('reason'), str) and data['reason'], data)
            require(not any(k in data for k in ('minimumWindow', 'protectedInput', 'maximumWindow')), data)
        if reason:
            require(reason in data['reason'], name, reason, data)
        if deny:
            require(denied, 'fault not reached', name)
        self.results.append(dict(name=name, status='pass'))
        self.write('results.json', self.results)
        return data

    def checks(self):
        require(not self.rows("SELECT name FROM sqlite_master WHERE name IN('attachment_drafts','attachment_resources','attachment_messages','chat_attachment_queue')"), 'fresh schema was pre-initialized')
        self.preview('fresh-no-attachment-schema')
        self.preview('fresh-repeat-no-DDL')
        self.sql('PRAGMA query_only=ON')
        try:
            self.preview('fresh-already-query-only')
        finally:
            self.sql('PRAGMA query_only=OFF')
        self.preview('catalog-read-fault', available=False, reason='附件状态', deny={'sqlite_master', 'sqlite_schema'})
        self.chat('other')
        payload = b'Owned real staged attachment'
        single = self.value(self.lib.dc_attachment_stage(self.store, b'fresh', None, b'owned.txt', b'file', 2, payload, len(payload)))
        require(single.get('ok'), single)
        self.preview('single-real-draft', available=False, reason='待确认附件')
        self.preview('single-other-chat', chat='other')
        self.ok('attachments.remove', chat='fresh', expectedID=single['data']['id'])
        self.preview('initialized-empty')
        self.preview('draft-read-fault', available=False, reason='附件状态', deny={'attachment_drafts'})
        file = self.work / 'queued.txt'
        file.write_text('Owned queued text attachment')
        self.ok('attachments.queueFile', chat='fresh', path=str(file), format='text')
        self.preview('queued-real-draft', available=False, reason='待确认附件')
        self.preview('queued-other-chat', chat='other')
        self.preview('queue-read-fault', available=False, reason='附件状态', deny={'chat_attachment_queue'})
        pending = self.ok('attachments.pendingList', chat='fresh')
        require(len(pending['items']) == 1, pending)
        self.ok('attachments.removeQueued', chat='fresh', id=pending['items'][0]['id'], revision=pending['revision'])
        self.preview('queue-removed-empty')
        # Corrupt only this owned fixture AFTER real component initialization.
        # No replacement/fake table is manufactured, and preview must not repair it.
        self.sql('DROP TABLE attachment_messages')
        self.preview('partial-real-schema', available=False, reason='附件状态')
        require(sha(self.sdk.read_bytes()) == self.initial_sdk, 'SDK changed during run')

    def close(self):
        if self.store:
            self.lib.dc_close(self.store)
            self.store = None


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('sdk', type=Path)
    parser.add_argument('--stage', type=Path, required=True)
    parser.add_argument('--sdk-ready', action='store_true')
    parser.add_argument('--expect-sdk-sha256')
    args = parser.parse_args()
    stage = args.stage.resolve(strict=True)
    require(args.sdk_ready and stage.name == 'fresh-schema' and (stage / 'OWNER').is_file(), 'owned stage and ready signal required')
    sdk = args.sdk.resolve(strict=True)
    if args.expect_sdk_sha256:
        require(sha(sdk.read_bytes()) == args.expect_sdk_sha256, 'unexpected SDK identity')
    fixture = Fixture(sdk, stage)
    print('OWNED_RUN_ROOT=' + str(fixture.root), flush=True)
    try:
        fixture.checks()
    except BaseException:
        fixture.write('failure.json', dict(traceback=traceback.format_exc(), sdkSHA256=fixture.initial_sdk))
        raise
    finally:
        fixture.close()
    print('PASS actual facade fresh/lazy + single/queued/isolation/storage-fault preview; full schema/tables/files/connection unchanged; no App/model/network calls')


if __name__ == '__main__':
    main()
