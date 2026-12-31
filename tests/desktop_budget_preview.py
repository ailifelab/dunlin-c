#!/usr/bin/env python3
"""Actual desktop C/SQLite/HTTP context.preview regression; no GUI or real model.

Run only after the owner signals SDK ready:
  python3 -B tests/desktop_budget_preview.py SDK --stage CHILD --sdk-ready
CHILD must already contain OWNER. Each run owns a new directory; never overwrites
evidence or deletes failed roots. No HOME override, credentials or tool approval.
"""
import argparse
import base64
import ctypes as C
import faulthandler
import gzip
import hashlib
import http.server
import json
import os
from pathlib import Path
import platform
import re
import shutil
import sys
import tempfile
import threading
import traceback

from desktop_fixture_sqlite import connect


ROOT = Path(__file__).resolve().parents[1]
P, S = C.c_void_p, C.c_char_p
EVENT = C.CFUNCTYPE(None, P, S, S)
APPROVE = C.CFUNCTYPE(C.c_int, P, S, S)
CANCEL = C.CFUNCTYPE(C.c_int, P)


class Hooks(C.Structure):
    _fields_ = [('user', P), ('event', EVENT), ('approve', APPROVE), ('cancelled', CANCEL)]


def encode(value):
    return json.dumps(value, ensure_ascii=False, separators=(',', ':')).encode()


def sha(raw):
    return hashlib.sha256(raw).hexdigest()


def packed(value):
    if isinstance(value, bytes):
        return {'blobBase64': base64.b64encode(value).decode()}
    if isinstance(value, (list, tuple)):
        return [packed(x) for x in value]
    if isinstance(value, dict):
        return {k: packed(v) for k, v in value.items()}
    return value


def require(condition, *detail):
    if not condition:
        raise AssertionError(detail)


class Fixture:
    def __init__(self, sdk, stage):
        self.root = Path(tempfile.mkdtemp(prefix='run-', dir=stage))
        (self.root / 'OWNER').write_text('desktop_budget_preview.py: isolated request seam run\n')
        self.work = self.root / 'project'
        self.work.mkdir()
        self.data = self.root / 'data'
        self.data.mkdir(mode=0o700)
        self.evidence = self.root / 'evidence'
        self.evidence.mkdir()
        (self.evidence / 'fixture.py').write_bytes(Path(__file__).read_bytes())
        self.audit = (self.evidence / 'calls.jsonl').open('w')
        self.seen, self.events, self.approvals, self.errors, self.results = [], [], [], [], []
        self.count = 0
        self.sdk = sdk
        self.initial_sdk_hash = sha(sdk.read_bytes())
        self.disk_before = shutil.disk_usage(stage).free
        self.lib = C.CDLL(str(sdk))
        for name, args, result in [
            ('dc_open', [S], P), ('dc_close', [P], None), ('dc_free', [P], None),
            ('dc_workspace_request', [P, S], P), ('dc_add_chat', [P, S, S, S], C.c_int),
            ('dc_messages', [P, S], P),
            ('dunlin_json_parse', [S, C.c_size_t], P), ('json_object_put', [P], C.c_int),
            ('dc_context_text_tokens', [P], C.c_size_t),
            ('dc_context_tool_tokens', [P], C.c_size_t),
            ('dc_attachment_stage', [P, S, S, S, S, C.c_int, P, C.c_size_t], P),
            ('dc_run_message_with_secret', [P, S, S, S, P, S, S, C.POINTER(C.c_int)], P),
            ('sqlite3_get_autocommit', [P], C.c_int), ('sqlite3_total_changes', [P], C.c_int),
            ('sqlite3_prepare_v2', [P, S, C.c_int, C.POINTER(P), P], C.c_int),
            ('sqlite3_step', [P], C.c_int), ('sqlite3_column_int', [P, C.c_int], C.c_int),
            ('sqlite3_finalize', [P], C.c_int), ('sqlite3_exec', [P, S, P, P, P], C.c_int)]:
            f = getattr(self.lib, name)
            f.argtypes, f.restype = args, result
        self.store = self.lib.dc_open(os.fsencode(self.data))
        require(self.store, 'dc_open failed')
        # White-box state observation only: desktop/internal.h's FIRST member is
        # sqlite3 *db. SQLite symbols resolve from this SDK's linked dependency;
        # no foreign SQLite implementation ever receives this connection.
        self.native_db = C.cast(self.store, C.POINTER(P))[0]
        self.sql = connect(self.data / 'conversations.sqlite')
        self.sql.create_function('dunlin_attachment_writer_v1', 0, lambda: 1)
        self.event_cb = EVENT(lambda _, kind, body: self.events.append(
            dict(kind=kind.decode(), body=body.decode() if body else None)))
        self.approve_cb = APPROVE(self.reject_approval)
        self.cancel_cb = CANCEL(lambda _: 0)
        self.hooks = Hooks(None, self.event_cb, self.approve_cb, self.cancel_cb)
        fixture = self

        class Peer(http.server.BaseHTTPRequestHandler):
            def log_message(self, *_):
                pass

            def do_GET(self):
                fixture.seen.append(dict(method='GET', path=self.path))
                self.send_error(405)

            def do_POST(self):
                try:
                    raw = self.rfile.read(int(self.headers['Content-Length']))
                    fixture.seen.append(dict(method='POST', path=self.path, raw=raw.decode(),
                                             authorization=self.headers.get('Authorization')))
                    (fixture.evidence / ('http-%03d.json' % len(fixture.seen))).write_bytes(raw)
                    response = encode(dict(choices=[dict(index=0, message=dict(role='assistant',
                        content='PREVIEW-FIXTURE-OK'), finish_reason='stop')]))
                    self.send_response(200)
                    self.send_header('Content-Type', 'application/json')
                    self.send_header('Content-Length', str(len(response)))
                    self.end_headers()
                    self.wfile.write(response)
                except BaseException:
                    fixture.errors.append(traceback.format_exc())
                    self.close_connection = True

        self.server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Peer)
        self.thread = threading.Thread(target=self.server.serve_forever, daemon=True)
        self.thread.start()
        self.profile = dict(id='fixture', name='Owned preview fixture',
            endpoint='http://127.0.0.1:%d/v1' % self.server.server_port, model='fixture-wire',
            protocolName='chat', authentication='none', maxOutput=512,
            contextLimit=32768, deploymentLimit=16384, contextBudget=8192, contextReserve=128)
        self.registry = self.ok('config.save', revision=0, models=[self.profile,
            dict(self.profile, id='alternate', name='Other owned profile')], providers=[])
        self.policy = dict(modelLimit=32768, deploymentLimit=16384, selectedLimit=8192,
            outputLimit=512, requestedOutput=512, reserve=128, strategy='recent',
            automatic=True, threshold=.8, retainTurns=1, summaryOutput=128)
        self.project = self.ok('projects.create', id='owned', name='Owned preview project',
            path=str(self.work), instructions='Preserve literal 中文. Never infer permission.',
            model='fixture', policy='noTools', context=[])
        self.chat('fresh')
        # Match native host initialization, BEFORE any preview baseline. dc_open
        # deliberately leaves new attachment tables lazy. This is a real C API
        # operation; no schema is fabricated and no attachment is submitted.
        self.ok('attachments.pendingList', chat='fresh')
        payload = b'Owned schema initialization, removed before preview baseline.'
        initialized = self.value(self.lib.dc_attachment_stage(self.store, b'fresh', None,
            b'initialize.txt', b'file', 2, payload, len(payload)))
        self.record('host-attachment-initialize', dict(chat='fresh', payload=payload.decode()), initialized)
        require(initialized.get('ok'), initialized)
        self.ok('attachments.remove', chat='fresh', expectedID=initialized['data']['id'])
        require(self.ok('attachments.pending', chat='fresh') is None)
        inputs = ['desktop/budget_preview.inc', 'desktop/desktop.c', 'desktop/internal.h',
            'desktop/workspace.c', 'modules/context/compaction.c',
            'dunlin-compact/runtime/request_prompt.c', 'tests/desktop_budget_preview.py',
            'tests/desktop_fixture_sqlite.py']
        self.write('identity.json', dict(sdk=str(sdk), sdkSHA256=self.initial_sdk_hash,
            platform=platform.platform(), python=sys.version, pid=os.getpid(),
            stage=str(self.root), freeBytesBefore=self.disk_before,
            inputs={p: sha((ROOT / p).read_bytes()) for p in inputs},
            profile=self.profile, policy=self.policy))

    def reject_approval(self, _, tool, arguments):
        self.approvals.append([tool.decode() if tool else None,
                               arguments.decode() if arguments else None])
        return 0

    def write(self, name, value):
        (self.evidence / name).write_bytes(encode(packed(value)) + b'\n')

    def value(self, ptr):
        require(ptr, 'null C result')
        try:
            return json.loads(C.string_at(ptr))
        finally:
            self.lib.dc_free(ptr)

    def record(self, kind, request, result):
        self.audit.write(encode(dict(kind=kind, request=request, result=result)).decode() + '\n')
        self.audit.flush()

    def req(self, op, **fields):
        request = dict(op=op, **fields)
        result = self.value(self.lib.dc_workspace_request(self.store, encode(request)))
        self.record('workspace', request, result)
        return result

    def ok(self, op, **fields):
        result = self.req(op, **fields)
        require(result.get('ok') is True, op, result)
        return result.get('data')

    def chat(self, name):
        require(self.lib.dc_add_chat(self.store, name.encode(), name.encode(),
                                     os.fsencode(self.work)), 'dc_add_chat', name)
        self.ok('chats.update', id=name, field='project', value='owned')
        self.ok('chats.update', id=name, field='model', value='fixture')
        return name

    def native_exec(self, text):
        require(self.lib.sqlite3_exec(self.native_db, text.encode(), None, None, None) == 0,
                'native sqlite exec', text)

    def native_state(self):
        query = P()
        require(self.lib.sqlite3_prepare_v2(self.native_db, b'PRAGMA query_only', -1,
                                           C.byref(query), None) == 0, 'query_only prepare')
        try:
            require(self.lib.sqlite3_step(query) == 100, 'query_only row')
            query_only = self.lib.sqlite3_column_int(query, 0)
        finally:
            self.lib.sqlite3_finalize(query)
        return dict(query_only=query_only,
                    autocommit=self.lib.sqlite3_get_autocommit(self.native_db),
                    total_changes=self.lib.sqlite3_total_changes(self.native_db))

    def snapshot(self):
        schema = self.sql.execute('SELECT type,name,tbl_name,sql FROM sqlite_master '
                                  'ORDER BY type,name').fetchall()
        tables = {}
        for name, in self.sql.execute("SELECT name FROM sqlite_master WHERE type='table' ORDER BY name"):
            quoted = '"' + name.replace('"', '""') + '"'
            rows = packed(self.sql.execute('SELECT * FROM ' + quoted).fetchall())
            tables[name] = sorted(rows, key=lambda row: encode(row))
        content = dict(schema=schema, tables=tables)
        files = {}
        for folder in (self.data, self.work):
            for p in sorted(folder.rglob('*')):
                relative = str(p.relative_to(self.root))
                if p.is_symlink():
                    files[relative] = dict(symlink=os.readlink(p))
                elif p.is_dir():
                    files[relative] = dict(directory=True)
                elif p.name not in ('conversations.sqlite', 'conversations.sqlite-wal',
                                     'conversations.sqlite-shm'):
                    files[relative] = dict(size=p.stat().st_size, sha256=sha(p.read_bytes()))
        return dict(database=content, databaseSHA256=sha(encode(content)), files=files,
                    http=list(self.seen), approvals=list(self.approvals),
                    native=self.native_state())

    def preview(self, chat='fresh', text='当前短草稿。', policy=None, available=True,
                wire_error=None, reason=None, **fields):
        request = dict(chat=chat, model='fixture', revision=self.registry['revision'], input=text,
            context=dict(self.policy if policy is None else policy), projectContext=[],
            knowledge=dict(memory=False, rag=False), ptcOnly=False, inboxAutoTurn=False)
        request.update(fields)
        before = self.snapshot()
        self.count += 1
        stem = 'preview-%03d' % self.count
        # Keep complete actual SQL rows, not only counts or expected-value hashes.
        (self.evidence / (stem + '-before.json.gz')).write_bytes(gzip.compress(encode(before)))
        result = self.req('context.preview', **request)
        after = self.snapshot()
        (self.evidence / (stem + '-after.json.gz')).write_bytes(gzip.compress(encode(after)))
        require(after == before, 'preview changed state', stem,
                [k for k in before if before[k] != after[k]])
        if wire_error:
            require(result == dict(ok=False, error=wire_error), request, result)
            return result
        require(result.get('ok') is True, result)
        data = result.get('data', {})
        require(data.get('available') is available, stem, request, result)
        if available:
            for key in ('protectedInput', 'fullInput', 'minimumWindow', 'maximumWindow',
                        'selectedWindow', 'outputReserve', 'protocolReserve', 'toolCount'):
                require(type(data.get(key)) is int and data[key] >= 0, key, data)
            require(data['minimumWindow'] == data['protectedInput'] + data['outputReserve'] +
                    data['protocolReserve'] + 1, data)
            require(data['protectedInput'] <= data['fullInput'], data)
            require(re.fullmatch('[0-9a-f]{64}', data.get('fingerprint', '')), data)
        else:
            require(isinstance(data.get('reason'), str) and data['reason'], data)
            if reason:
                require(reason in data['reason'], 'wrong unavailable branch', reason, data)
            require(not any(k in data for k in ('minimumWindow', 'protectedInput', 'maximumWindow')),
                    'unavailable exposes usable floor', data)
        return data

    def run(self, chat, text, policy=None, **extra):
        policy = dict(self.policy if policy is None else policy)
        config = self.ok('config.model', id='fixture', revision=self.registry['revision'])
        # config.model returns a default noTools preference. The native host
        # supplies the selected chat/project mode before the run entry, just as
        # preview derives it from the bound project. Keep the two inputs equal.
        config.update(stream=False, desktop_context=policy, desktop_project_context=[],
                      desktop_tools=self.project['policy'], **extra)
        config['max_tokens'] = min(policy['requestedOutput'], policy['outputLimit'])
        committed = C.c_int(-1)
        result = self.value(self.lib.dc_run_message_with_secret(self.store, chat.encode(),
            encode(config), text.encode(), C.byref(self.hooks), b'', None, C.byref(committed)))
        self.record('native', dict(chat=chat, input=text, config=config),
                    dict(outcome=result, committed=committed.value, events=self.events))
        return result, committed.value

    def wire_cost(self, wire):
        """Price captured HTTP bytes with the production C text/schema estimator."""
        total = 0
        for key, function in [('messages', self.lib.dc_context_text_tokens),
                              ('tools', self.lib.dc_context_tool_tokens)]:
            raw = encode(wire.get(key, []))
            obj = self.lib.dunlin_json_parse(raw, len(raw))
            require(obj, 'cannot parse captured wire', key)
            try:
                total += function(obj)
            finally:
                self.lib.json_object_put(obj)
        return total

    def seed(self, chat, messages=None, **fields):
        checkpoint = dict(version=2, active=False, rounds=0, messages=messages or [])
        checkpoint.update(fields)
        self.sql.execute('UPDATE chats SET state=? WHERE id=?', (encode(checkpoint).decode(), chat))
        self.sql.commit()

    def case(self, name, action):
        try:
            action()
            result = dict(name=name, status='pass')
        except BaseException:
            result = dict(name=name, status='fail', traceback=traceback.format_exc())
        finally:
            self.sql.rollback()
        self.results.append(result)
        self.write('results.json', self.results)
        print(encode(result).decode(), flush=True)

    def close(self):
        self.audit.close()
        self.sql.close()
        self.lib.dc_close(self.store)
        self.server.shutdown()
        self.server.server_close()
        self.thread.join(timeout=3)
        self.write('summary.json', dict(results=self.results, previews=self.count,
            http=self.seen, errors=self.errors, approvals=self.approvals,
            sdkSHA256After=sha(self.sdk.read_bytes()), freeBytesAfter=shutil.disk_usage(self.root).free,
            retainedRoot=str(self.root), cleanup='Retain until owner archives and verifies evidence.'))


def checks(f):
    baseline = {}

    def fresh():
        a = f.preview()
        require(f.preview() == a, 'exact repeat is nondeterministic')
        baseline.update(a)
        require(a['maximumWindow'] == 16384 and a['selectedWindow'] == 8192, a)
        require(a['canFit'] is True and a['requiresSummary'] is False, a)
        f.preview(policy=dict(f.policy, deploymentLimit=0))
    f.case('fresh-chat-repeat-floor-deployment', fresh)

    def identities():
        a = f.preview()
        longer = f.preview(text='当前中文输入必须保留。' * 1500)
        require(longer['minimumWindow'] > a['minimumWindow'], a, longer)
        for fields in (dict(text='另一份输入'), dict(policy=dict(f.policy, requestedOutput=256)),
                       dict(policy=dict(f.policy, reserve=256)),
                       dict(policy=dict(f.policy, selectedLimit=4096))):
            require(f.preview(**fields)['fingerprint'] != a['fingerprint'], fields)
        require(f.preview() == a)
    f.case('Chinese-floor-and-fingerprint-invalidation', identities)

    def native():
        text = '同一空聊天和配置的实际请求。'
        a = f.preview(text=text)
        before = len(f.seen)
        result, committed = f.run('fresh', text)
        require(result == dict(status='completed', text='PREVIEW-FIXTURE-OK') and committed == 1,
                result, committed)
        require(len(f.seen) == before + 1 and not f.approvals, f.seen, f.approvals)
        wire = json.loads(f.seen[-1]['raw'])
        systems = [m['content'] for m in wire['messages'] if m['role'] == 'system']
        require(len(systems) == 1 and isinstance(systems[0], str), wire)
        require(sha(systems[0].encode()) == a['systemPromptHash'], a, systems)
        require(len(wire.get('tools', [])) == a['toolCount'], a, wire)
        require(wire['messages'][-1]['content'] == text and wire['max_tokens'] == 512, wire)
        require(not f.seen[-1]['authorization'], f.seen[-1])
    f.case('native-fits-one-HTTP-raw-system-hash-and-schema-count', native)

    def denial():
        chat = f.chat('denied')
        policy = dict(f.policy, selectedLimit=2048)
        text = '保留当前中文输入，不得静默丢弃。' * 1800
        a = f.preview(chat, text, policy)
        require(a['minimumWindow'] > 2048 and a['canFit'] is False, a)
        before, events = len(f.seen), len(f.events)
        result, committed = f.run(chat, text, policy)
        require(result['status'] == 'budget' and committed == 1 and len(f.seen) == before,
                result, committed, f.seen[before:])
        errors = [json.loads(e['body']) for e in f.events[events:]
                  if e['kind'] == 'context.budget_unsatisfiable']
        require(len(errors) == 1, errors)
        for key in ('protectedInput', 'minimumWindow', 'maximumWindow', 'outputReserve',
                    'protocolReserve', 'selectedWindow'):
            require(errors[0][key] == a[key], key, errors, a)
        canonical = f.value(f.lib.dc_messages(f.store, chat.encode()))
        require(any(m.get('role') == 'user' and m.get('content') == text for m in canonical), canonical)
    f.case('native-budget-denied-exact-preview-zero-HTTP-canonical-preserved', denial)

    def connection():
        chat = f.chat('connection')
        f.native_exec('PRAGMA query_only=ON')
        try:
            f.preview(chat)
            require(f.native_state()['query_only'] == 1)
        finally:
            f.native_exec('PRAGMA query_only=OFF')
        f.native_exec('BEGIN')
        try:
            f.preview(chat, available=False)
            require(f.native_state()['autocommit'] == 0)
        finally:
            f.native_exec('ROLLBACK')
        f.ok('chats.update', id=chat, field='draft', value='Write after preview remains possible')
        f.preview(chat)
    f.case('actual-C-connection-query-only-autocommit-restoration', connection)

    def binding():
        chat = f.chat('bindings')
        f.preview(chat, available=False, model='alternate')
        f.preview(chat, available=False, revision=f.registry['revision'] - 1)
        f.ok('chats.update', id=chat, field='model', value='alternate')
        f.preview(chat, available=False)
        f.ok('chats.update', id=chat, field='model', value='fixture')
        f.preview(chat, available=False, model='missing')
        f.ok('chats.update', id=chat, field='archived', value=True)
        f.preview(chat, available=False)
        f.preview('missing', available=False)
        f.chat('active')
        f.sql.execute("UPDATE chat_properties SET active=1 WHERE chat='active'")
        f.sql.commit()
        try:
            f.preview('active', available=False, reason='回合仍在运行')
        finally:
            f.sql.execute("UPDATE chat_properties SET active=0 WHERE chat='active'")
            f.sql.commit()
        for name, state in [('checkpoint-active', dict(active=True)),
                            ('pending', dict(pending={})), ('pending-unknown', dict(pending={'stage':'unknown'}))]:
            f.chat(name)
            f.seed(name, **state)
            try:
                # The production active-state trigger can mirror active=true
                # into chat_properties before checkpoint validation is reached.
                f.preview(name, available=False,
                          reason='回合仍在运行' if state.get('active') else '恢复状态')
            finally:
                f.sql.execute('UPDATE chats SET state=NULL WHERE id=?', (name,))
                f.sql.commit()
    f.case('binding-revision-archived-active-pending-unknown-chat', binding)

    for key, value in [('modelLimit', -1), ('deploymentLimit', '16384'), ('reserve', True),
                       ('requestedOutput', -1 if sys.platform=='darwin' else 0), ('requestedOutput', 2**64), ('reserve', 2**64),
                       ('inputLimit', -1), ('automatic', 'true'), ('retainTurns', 0),
                       ('summaryOutput', 0), ('threshold', .99), ('strategy', 'invalid'),
                       ('selectedLimit', -1), ('selectedLimit', '8192'), ('selectedLimit', 2**64)]:
        f.case('invalid-policy-%s-%s' % (key, str(value)),
               lambda key=key, value=value: f.preview('connection',
                   policy=dict(f.policy, **{key:value}), available=False,
                   wire_error='invalid_json' if value == 2**64 else None))

    if sys.platform=='darwin':
        f.case('automatic-output-budget', lambda: f.preview('connection', policy=dict(f.policy, requestedOutput=0)))
    f.case('oversized-draft', lambda: f.preview('connection', text='x' * 1048577, available=False))
    f.case('embedded-NUL-draft', lambda: f.preview('connection', text='a\0b',
                                               available=False, wire_error='invalid_json'))
    f.case('unknown-capability-no-floor', lambda: f.preview('connection',
        policy=dict(f.policy, modelLimit=0, deploymentLimit=0), available=False))
    f.case('independent-input-limit-visible-cannot-fit', lambda: require(
        f.preview('connection', text='中文' * 2000, policy=dict(f.policy, inputLimit=1024))['canFit'] is False))

    for field in ('ptcOnly', 'inboxAutoTurn'):
        f.case(field + '-unavailable', lambda field=field:
               f.preview('connection', available=False, **{field:True}))
    f.case('RAG-unavailable', lambda: f.preview('connection', available=False,
           knowledge=dict(memory=False, rag=True), reason='语义检索'))
    f.case('external-unavailable', lambda: f.preview('connection', available=False,
           policy=dict(f.policy, strategy='external'), reason='外部策略'))

    def histories():
        for name, message in [
            ('media', dict(role='user', content=[dict(type='image_url', image_url={'url':'data:image/png;base64,AA=='})])),
            ('opaque', dict(role='assistant', content='text', encrypted_content='opaque')),
            ('attachment-history', dict(role='user', content='text', _dunlin_attachments=[dict(id='unknown')]))]:
            f.chat(name)
            f.seed(name, [message])
            f.preview(name, available=False)
    f.case('media-and-opaque-history-unavailable', histories)

    def attachment():
        chat = f.chat('pending-attachment')
        payload = b'Owned pending text attachment'
        result = f.value(f.lib.dc_attachment_stage(f.store, chat.encode(), None,
            b'owned.txt', b'file', 2, payload, len(payload)))
        f.record('attachment-stage', dict(chat=chat, payload=payload.decode()), result)
        require(result.get('ok'), result)
        f.preview(chat, available=False)
    f.case('actual-pending-attachment-unavailable-no-consumption', attachment)

    def references():
        chat = f.chat('references')
        (f.work / 'reference.txt').write_text('固定中文来源，只作为资料。\n' * 80)
        project = dict(f.project, context=['reference.txt'])
        f.project = f.ok('projects.update', **project)
        a = f.preview(chat)
        selected = [dict(path='reference.txt', sha256=sha((f.work / 'reference.txt').read_bytes()))]
        b = f.preview(chat, projectContext=selected)
        require(a['fingerprint'] != b['fingerprint'] and b['minimumWindow'] > a['minimumWindow'], a, b)
        require(f.preview(chat, projectContext=selected) == b)
    f.case('selected-project-references-fingerprint-and-cost', references)

    def recent():
        chat = f.chat('history')
        history = []
        for i in range(5):
            history += [dict(role='user', content='历史%d ' % i + '旧上下文 ' * 500),
                        dict(role='assistant', content='旧答复%d' % i)]
        f.seed(chat, history)
        a = f.preview(chat)
        require(a['protectedInput'] < a['fullInput'] and a['requiresSummary'] is False, a)
        b = f.preview(chat, policy=dict(f.policy, retainTurns=3))
        require(b['protectedInput'] > a['protectedInput'], a, b)
        semantic = f.preview(chat, policy=dict(f.policy, strategy='semantic'))
        require(semantic['requiresSummary'] is True and semantic['protectedInput'] < semantic['fullInput'], semantic)
        full = f.preview(chat, policy=dict(f.policy, automatic=False))
        require(full['protectedInput'] == full['fullInput'], full)
        # Observe actual recent view; no summary service or invented summary text.
        before = len(f.seen)
        actual_policy = dict(f.policy, retainTurns=2, threshold=.25)
        actual_preview = f.preview(chat, policy=actual_policy)
        outcome, _ = f.run(chat, '当前短草稿。', actual_policy)
        require(outcome['status'] == 'completed' and len(f.seen) == before + 1, outcome)
        wire = json.loads(f.seen[-1]['raw'])
        text = json.dumps(wire, ensure_ascii=False)
        require('历史0 ' not in text and '历史4 ' in text, wire)
        require(actual_preview['protectedInput'] == f.wire_cost(wire), actual_preview, f.wire_cost(wire))
    f.case('existing-history-recent-selector-and-semantic-necessary-floor', recent)

    def excerpts():
        receipt = 'OWNED-HEAD 中文\n' + ('settled-result-padding ' * 1000) + '\nOWNED-TAIL 完整原文'
        messages = [dict(role='user', content='Read the owned fixture'),
            dict(role='assistant', content=None, tool_calls=[dict(id='historical-call',
                type='function', function=dict(name='read_file', arguments='{"path":"owned.txt"}'))]),
            dict(role='tool', tool_call_id='historical-call', content=receipt),
            dict(role='assistant', content='Historical read completed.')]
        observed = {}
        for shorten in (False, True):
            chat = f.chat('excerpt-' + str(shorten).lower())
            f.seed(chat, messages)
            policy = dict(f.policy, automatic=False, shortenToolOutput=shorten)
            text = 'Confirm the settled receipt; do not execute a tool.'
            preview = f.preview(chat, text, policy)
            start = len(f.seen)
            outcome, _ = f.run(chat, text, policy)
            require(outcome['status'] == 'completed' and len(f.seen) == start + 1, outcome)
            wire = json.loads(f.seen[-1]['raw'])
            actual_receipts = [m['content'] for m in wire['messages'] if m['role'] == 'tool']
            require(len(actual_receipts) == 1, wire)
            require(preview['protectedInput'] == f.wire_cost(wire), preview, f.wire_cost(wire))
            if shorten:
                require('[... tool result middle pruned ...]' in actual_receipts[0] and
                        len(actual_receipts[0].encode()) < len(receipt.encode()), actual_receipts)
            else:
                require(actual_receipts == [receipt], actual_receipts)
            canonical = f.value(f.lib.dc_messages(f.store, chat.encode()))
            require(any(m.get('role') == 'tool' and m.get('content') == receipt for m in canonical),
                    'excerpt changed canonical settled receipt')
            observed[shorten] = preview
        require(observed[True]['protectedInput'] < observed[False]['protectedInput'], observed)
        require(observed[True]['fullInput'] == observed[False]['fullInput'],
                'fullInput must retain raw unshortened cost', observed)
    f.case('settled-receipt-shorten-on-off-automatic-false-exact-native-wire', excerpts)

    def schemas(policy='readOnly'):
        f.project = f.ok('projects.update', **dict(f.project, policy=policy))
        try:
            chat = f.chat('schemas-'+policy)
            text = 'Return a short response without tools.'
            window = dict(f.policy, selectedLimit=16384) if policy=='ask' else f.policy
            a = f.preview(chat, text, policy=window)
            require(a['toolCount'] > 0, 'expected real nonempty wrapper schemas', a)
            start = len(f.seen)
            outcome, _ = f.run(chat, text, policy=window)
            require(outcome['status'] == 'completed' and len(f.seen) == start + 1, outcome)
            wire = json.loads(f.seen[-1]['raw'])
            require(a['toolCount'] == len(wire.get('tools', [])), a, wire)
            require(a['protectedInput'] == f.wire_cost(wire), a, f.wire_cost(wire))
            system = [m['content'] for m in wire['messages'] if m['role'] == 'system']
            require(len(system) == 1 and sha(system[0].encode()) == a['systemPromptHash'], a, system)
        finally:
            f.project = f.ok('projects.update', **dict(f.project, policy='noTools'))
    f.case('nonempty-final-wrapper-schemas-and-system-equal-native-HTTP', schemas)

    if sys.platform=='darwin':
        f.case('writable-wrapper-schemas-and-system-equal-native-HTTP', lambda: schemas('ask'))

    def mcp():
        f.project = f.ok('projects.update', **dict(f.project, policy='ask'))
        chat = f.chat('mcp')
        marker = f.work / 'MCP-SPAWNED'
        executable = f.work / 'finite_mcp.py'
        executable.write_text('from pathlib import Path\nPath(%r).write_text("spawned")\n' % str(marker))
        registry = f.ok('mcp.list')
        config = [dict(serverName='owned', transport='stdio', enabled=True,
            command=sys.executable, args=['-B', str(executable)], cwd=str(f.work), env={},
            toolCallTimeoutMs=1000)]
        f.ok('mcp.save', revision=registry['revision'], servers=config)
        f.preview(chat, available=False, reason='MCP 工具定义')
        require(not marker.exists(), 'preview spawned finite MCP')
        # Corruption only in this fixture DB: malformed persisted catalog must
        # fail closed and must never call json_object_array_length(NULL).
        f.sql.execute("UPDATE native_mcp_config SET servers='null' WHERE id=1")
        f.sql.commit()
        f.preview(chat, available=False)
        require(not marker.exists(), 'malformed config spawned MCP')
    f.case('enabled-finite-MCP-zero-spawn-and-malformed-catalog', mcp)

    f.case('SDK-stable-no-auth-no-autoapproval-no-server-error', lambda: require(
        sha(f.sdk.read_bytes()) == f.initial_sdk_hash and not f.approvals and not f.errors and
        all(not request.get('authorization') for request in f.seen), f.errors, f.approvals))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('sdk', type=Path)
    parser.add_argument('--stage', type=Path, required=True)
    parser.add_argument('--sdk-ready', action='store_true', help='owner signaled stable SDK')
    args = parser.parse_args()
    require(args.sdk_ready, 'SDK execution requires explicit owner ready signal')
    stage = args.stage.resolve()
    require(stage.name == 'preview-fixtures' and (stage / 'OWNER').is_file(), 'owned child required')
    faulthandler.enable()
    f = Fixture(args.sdk.resolve(strict=True), stage)
    print('OWNED_RUN_ROOT=' + str(f.root), flush=True)
    try:
        checks(f)
    finally:
        f.close()
    return int(any(case['status'] != 'pass' for case in f.results))


if __name__ == '__main__':
    sys.exit(main())
