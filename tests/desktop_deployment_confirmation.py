#!/usr/bin/env python3
"""Actual C facade deployment confirmation contracts, GET-only local catalog.

No App, model POST, vault/credential access or second canonical writer. Run ONLY
after the parent explicitly declares the supplied SDK ready. The caller owns an
existing c-tests child with OWNER; every run retains a new isolated root/evidence.
Fault triggers use that one writer's own SQLite, outside each tested operation.
"""
import argparse
import base64
import copy
import ctypes as C
import hashlib
import http.server
import json
from pathlib import Path
import tempfile
import threading
import traceback

ROOT = Path(__file__).resolve().parents[1]
P, S = C.c_void_p, C.c_char_p
VIEWS = ('deploymentCapabilitiesRecord', 'deploymentCapabilitiesRevision', 'deploymentCapabilityIssue')
DEFAULT = object()


def packed(value):
    return json.dumps(value, ensure_ascii=False, separators=(',', ':')).encode()


def sha(raw):
    return hashlib.sha256(raw).hexdigest()


def require(condition, *detail):
    if not condition:
        raise AssertionError(detail)


class Caps(C.Structure):
    _fields_ = [(k, C.c_uint64) for k in ('model', 'deployment', 'selected', 'client', 'output', 'requested', 'reserve')]


class Range(C.Structure):
    _fields_ = [(k, C.c_uint64) for k in ('minimum', 'maximum', 'recommended', 'selected', 'output', 'input_budget')]


class Fixture:
    def __init__(self, sdk, stage):
        self.root = Path(tempfile.mkdtemp(prefix='run-', dir=stage))
        self.data = self.root / 'data'
        self.data.mkdir(mode=0o700)
        self.calls, self.http, self.cases = [], [], []
        self.store = self.server = None
        self.sdk, self.sdk_hash = sdk, sha(sdk.read_bytes())
        self.lib = C.CDLL(str(sdk))
        for name, args, result in [
            ('dc_open', [S], P), ('dc_close', [P], None), ('dc_free', [P], None),
            ('dc_workspace_request', [P, S], P), ('dc_read_view', [S, S], P),
            ('dc_confirm_model_deployment', [P, S, C.c_int64, S], P),
            ('dc_probe_model_capabilities', [P, S, C.c_int64, S, P], P),
            ('dc_context_budget_with_input_limit', [C.POINTER(Caps), C.c_uint64, C.POINTER(Range)], C.c_int),
            ('sqlite3_prepare_v2', [P, S, C.c_int, C.POINTER(P), P], C.c_int),
            ('sqlite3_step', [P], C.c_int), ('sqlite3_finalize', [P], C.c_int),
            ('sqlite3_column_count', [P], C.c_int), ('sqlite3_column_type', [P, C.c_int], C.c_int),
            ('sqlite3_column_int64', [P, C.c_int], C.c_int64), ('sqlite3_column_double', [P, C.c_int], C.c_double),
            ('sqlite3_column_text', [P, C.c_int], P), ('sqlite3_column_blob', [P, C.c_int], P),
            ('sqlite3_column_bytes', [P, C.c_int], C.c_int), ('sqlite3_get_autocommit', [P], C.c_int),
            ('sqlite3_exec', [P, S, P, P, P], C.c_int)]:
            fn = getattr(self.lib, name)
            fn.argtypes, fn.restype = args, result
        self.store = self.lib.dc_open(bytes(self.data))
        require(self.store, 'canonical writer open')
        self.db = C.cast(self.store, C.POINTER(P))[0]  # internal.h first field; SDK's SQLite exclusively.
        self.catalog = dict(model_revision='fixture-model@1', tokenizer_revision='fixture-tokenizer@1')
        fixture = self

        class Catalog(http.server.BaseHTTPRequestHandler):
            def log_message(self, *_):
                pass

            def do_GET(self):
                fixture.http.append(dict(method='GET', path=self.path, authorization=bool(self.headers.get('Authorization'))))
                fixture.write('http.json', fixture.http)
                if self.path != '/v1/models' or self.headers.get('Authorization'):
                    self.send_error(400)
                    return
                body = packed({'data': [dict(id='fixture-model', context_window=65536,
                    input_token_limit=32768, max_output_tokens=2048, input_modalities=['text', 'image'], **fixture.catalog)]})
                self.send_response(200)
                self.send_header('Content-Type', 'application/json')
                self.send_header('Content-Length', str(len(body)))
                self.end_headers()
                self.wfile.write(body)

            def do_POST(self):
                fixture.http.append(dict(method='POST', path=self.path))
                fixture.write('http.json', fixture.http)
                self.send_error(405, 'No model requests allowed')

        self.server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Catalog)
        threading.Thread(target=self.server.serve_forever, daemon=True).start()
        self.base = dict(id='owned-deployment', name='Owned deployment declaration',
            endpoint='http://127.0.0.1:%d/v1' % self.server.server_port,
            model='fixture-model', protocolName='chat', authentication='none',
            maxOutput=128, contextReserve=128, deploymentLimit=16384, outputLimit=1024)
        self.write('identity.json', dict(sdk=str(sdk), sdkSHA256=self.sdk_hash,
            testSHA256=sha(Path(__file__).read_bytes()),
            scope='Direct C host + GET-only loopback fixture; no native/provider/model/credential acceptance',
            inputs={str(p.relative_to(ROOT)): sha(p.read_bytes()) for p in [
                ROOT/'include/dunlin/desktop.h', ROOT/'modules/providers/registry.c',
                ROOT/'modules/providers/capability_records.inc', ROOT/'include/dunlin/model_capabilities.h',
                *sorted((ROOT/'modules/providers').glob('*deployment*.inc'))]}))

    def write(self, name, value):
        (self.root / name).write_bytes(packed(value) + b'\n')

    def take(self, pointer):
        require(pointer, 'NULL result')
        try:
            return json.loads(C.string_at(pointer))
        finally:
            self.lib.dc_free(pointer)

    def req(self, op, **fields):
        request = dict(op=op, **fields)
        result = self.take(self.lib.dc_workspace_request(self.store, packed(request)))
        self.calls.append(dict(request=request, reply=result))
        self.write('calls.json', self.calls)
        return result

    def ok(self, op, **fields):
        value = self.req(op, **fields)
        require(value.get('ok') is True, value)
        return value.get('data')

    def registry(self):
        return self.ok('config.list')

    def row(self, registry=None, ident='owned-deployment'):
        registry = self.registry() if registry is None else registry
        return next(x for x in registry['models'] if x['id'] == ident)

    def save(self, models, registry=None):
        registry = self.registry() if registry is None else registry
        return self.ok('config.save', revision=registry['revision'], models=models, providers=registry['providers'])

    def edit(self, updates=None, remove=()):
        registry = self.registry()
        models = copy.deepcopy(registry['models'])
        target = self.row(dict(models=models))
        target.update(updates or {})
        for key in remove:
            target.pop(key, None)
        return self.save(models, registry)

    def sql(self, text):
        require(self.lib.sqlite3_exec(self.db, text.encode(), None, None, None) == 0, text)

    def rows(self, text):
        statement = P()
        require(self.lib.sqlite3_prepare_v2(self.db, text.encode(), -1, C.byref(statement), None) == 0, text)
        result = []
        try:
            while True:
                status = self.lib.sqlite3_step(statement)
                if status == 101:
                    return result
                require(status == 100, text, status)
                row = []
                for i in range(self.lib.sqlite3_column_count(statement)):
                    kind = self.lib.sqlite3_column_type(statement, i)
                    if kind == 5:
                        item = None
                    elif kind == 1:
                        item = self.lib.sqlite3_column_int64(statement, i)
                    elif kind == 2:
                        item = self.lib.sqlite3_column_double(statement, i)
                    else:
                        pointer = (self.lib.sqlite3_column_blob if kind == 4 else self.lib.sqlite3_column_text)(statement, i)
                        n = self.lib.sqlite3_column_bytes(statement, i)
                        raw = C.string_at(pointer, n) if n else b''
                        item = dict(blob=base64.b64encode(raw).decode()) if kind == 4 else raw.decode()
                    row.append(item)
                result.append(row)
        finally:
            self.lib.sqlite3_finalize(statement)

    def snapshot(self):
        schema = self.rows('SELECT type,name,tbl_name,sql FROM sqlite_master ORDER BY type,name')
        tables = {name: sorted(self.rows('SELECT * FROM "' + name.replace('"', '""') + '"'), key=packed)
                  for name, in self.rows("SELECT name FROM sqlite_master WHERE type='table' ORDER BY name")}
        files = {str(p.relative_to(self.data)): sha(p.read_bytes()) for p in sorted(self.data.rglob('*'))
                 if p.is_file() and not p.name.startswith('conversations.sqlite')}
        return dict(schema=schema, tables=tables, files=files,
            queryOnly=self.rows('PRAGMA query_only'), autocommit=self.lib.sqlite3_get_autocommit(self.db))

    def attempt(self, declaration=DEFAULT, revision=None, ident=b'owned-deployment', handle=None, raw=DEFAULT):
        registry = self.registry()
        if declaration is DEFAULT and raw is DEFAULT:
            row = self.row(registry)
            declaration = dict(contextLimit=row.get('deploymentLimit', 0), outputLimit=row.get('outputLimit', 0))
        raw = packed(declaration) if raw is DEFAULT else raw
        before_gets = len(self.http)
        result = self.take(self.lib.dc_confirm_model_deployment(self.store if handle is None else handle,
            ident, registry['revision'] if revision is None else revision, raw))
        self.calls.append(dict(host='dc_confirm_model_deployment', id=ident.decode() if ident else None,
            revision=registry['revision'] if revision is None else revision,
            declaration=raw.decode(errors='backslashreplace') if raw is not None else None, reply=result))
        self.write('calls.json', self.calls)
        require(len(self.http) == before_gets, 'Confirmation attempted transport')
        return result

    def confirm(self):
        before = self.rows('SELECT * FROM configuration_model_capabilities ORDER BY model')
        result = self.attempt()
        require(result.get('ok') is True and isinstance(result.get('data'), dict), result)
        registry = self.registry()
        require(result['data'] == registry, result, registry)
        require(before == self.rows('SELECT * FROM configuration_model_capabilities ORDER BY model'), 'Confirmation rewrote service observation')
        row = self.row(registry)
        record = row['deploymentCapabilitiesRecord']
        require(record['schemaVersion'] == 1 and record['source']['kind'] == 'deployment_confirmed', record)
        require(record['contextLimit'] == row.get('deploymentLimit', 0) and record['outputLimit'] == row.get('outputLimit', 0), record, row)
        require(record['inputLimit'] == 0 and record['inputModalities'] == [], record)
        require(record['source']['revision'] and type(record['source']['observedAt']) is int and record['source']['observedAt'] >= 0, record)
        stamp = row['deploymentCapabilitiesRevision']
        require(len(stamp) == 64 and all(x in '0123456789abcdef' for x in stamp), stamp)
        if row.get('capabilitiesRecord'):
            service = row['capabilitiesRecord']
            require(record['binding'] == service['binding'], record, service)
            for key in ('modelRevision', 'tokenizerRevision'):
                require(record.get(key) == service.get(key), record, service)
        return registry

    def rejected(self, name, **arguments):
        before = self.snapshot()
        result = self.attempt(**arguments)
        require(result.get('ok') is False and isinstance(result.get('error'), str), name, result)
        after = self.snapshot()
        self.write(name + '.json', dict(before=before, reply=result, after=after))
        require(before == after, 'Rejected confirmation mutated state', name)

    def observe(self):
        registry = self.registry()
        before = len(self.http)
        result = self.take(self.lib.dc_probe_model_capabilities(self.store, b'owned-deployment', registry['revision'], None, None))
        self.calls.append(dict(host='dc_probe_model_capabilities', reply=result))
        self.write('calls.json', self.calls)
        require(result.get('ok') and result.get('capabilitiesStored') and len(self.http) == before + 1, result)
        return result['registry']

    def invalidated(self):
        row = self.row()
        require('deploymentCapabilitiesRecord' not in row and 'deploymentCapabilitiesRevision' not in row, row)
        require(row.get('deploymentCapabilityIssue'), row)
        stored = self.rows("SELECT invalidated FROM configuration_model_deployments WHERE model='owned-deployment'")
        require(stored == [[1]], stored)

    def case(self, name, action):
        before = self.snapshot()
        try:
            action()
        except BaseException:
            self.write('case-failure.json', dict(name=name, traceback=traceback.format_exc(), before=before, after=self.snapshot()))
            raise
        self.cases.append(dict(name=name, status='pass'))
        self.write('results.json', self.cases)

    def checks(self):
        self.save([self.base])
        # Direct confirmation works with honestly unknown service versions.
        def unknown_service():
            record = self.row(self.confirm())['deploymentCapabilitiesRecord']
            require(all(record.get(k) is None for k in ('modelRevision', 'tokenizerRevision')), record)
        self.case('direct-exact-declaration-without-service', unknown_service)

        def copy_cannot_confirm():
            registry = self.registry()
            original = self.row(registry)
            forged = dict(original, id='forged-copy', name='Valid receipt copied through ordinary JSON')
            combined = self.save([original, forged], registry)
            target = self.row(combined, 'forged-copy')
            require(not any(k in target for k in VIEWS), target)
            require(not self.rows("SELECT * FROM configuration_model_deployments WHERE model='forged-copy'"))
            self.save([self.row(combined)], combined)
        self.case('valid-same-binding-record-copy-cannot-create-origin', copy_cannot_confirm)
        self.case('actual-GET-observation-and-separate-confirmed-record', lambda: (self.observe(), self.confirm()))
        service = copy.deepcopy(self.row()['capabilitiesRecord'])

        def forgery():
            registry = self.registry()
            row = self.row(registry)
            actual = copy.deepcopy(row['deploymentCapabilitiesRecord'])
            fake = copy.deepcopy(actual)
            fake['source']['revision'] = 'FORGED_DEPLOYMENT_ORIGIN'
            self.edit(dict(deploymentCapabilitiesRecord=fake, deploymentCapabilitiesRevision='f' * 64,
                deploymentCapabilityIssue='forged'))
            require(self.row()['deploymentCapabilitiesRecord'] == actual)
            require(self.row()['capabilitiesRecord'] == service)
            for op in ('config.confirmDeployment', 'config.deployment.confirm', 'dc_confirm_model_deployment'):
                before = self.snapshot()
                reply = self.req(op, id='owned-deployment', revision=self.registry()['revision'],
                    declaration=dict(contextLimit=16384, outputLimit=1024))
                require(reply.get('ok') is False and self.snapshot() == before, reply)
            portable = self.ok('config.preview', source=packed(dict(format='dunlin.config', version=1,
                models=[dict(row, deploymentCapabilitiesRecord=fake)], providers=[])).decode())
            require(all(not any(k in model for k in VIEWS) for model in portable['models']), portable)
            combined = self.ok('config.apply', plan=portable['plan'], confirmed=True)
            copied = [x for x in combined['models'] if x['id'] != 'owned-deployment']
            require(copied and all(not any(k in x for k in VIEWS) for x in copied), copied)
            require(self.row(combined)['deploymentCapabilitiesRecord'] == actual)
            stored = json.loads(self.rows('SELECT models FROM configuration_registry WHERE singleton=1')[0][0])
            require(all(not any(k in model for k in VIEWS) for model in stored), stored)
            self.save([self.row(combined)], combined)
        self.case('ordinary-config-import-and-RPC-cannot-forge-origin', forgery)

        def strict():
            self.rejected('stale-revision', revision=self.registry()['revision'] - 1)
            self.rejected('negative-revision', revision=-1)
            self.rejected('maximum-stale-revision', revision=2**63 - 1)
            self.rejected('missing-model', ident=b'missing')
            self.rejected('NULL-model', ident=None)
            self.rejected('empty-model', ident=b'')
            self.rejected('NULL-declaration', raw=None)
            for n, raw in enumerate((b'{}', b'null', b'[]', b'{', b'1',
                b'{"contextLimit":16384}', b'{"outputLimit":1024}',
                b'{"contextLimit":16384,"outputLimit":1024,"source":"deployment_confirmed"}',
                b'{"contextLimit":16384,"outputLimit":1024,"contextLimit":16384}',
                b'{"contextLimit\\u0000suffix":16384,"outputLimit":1024}')):
                self.rejected('malformed-%02d' % n, raw=raw)
            for key in ('contextLimit', 'outputLimit'):
                for n, value in enumerate((None, True, False, -1, -(2**63), 2**31, 2**63, 2**64,
                                           1.0, '16384', [], {})):
                    declaration = dict(contextLimit=16384, outputLimit=1024)
                    declaration[key] = value
                    self.rejected('type-%s-%02d' % (key, n), declaration=declaration)
            for declaration in (dict(contextLimit=16385, outputLimit=1024),
                                dict(contextLimit=16384, outputLimit=1025), dict(contextLimit=0, outputLimit=0)):
                self.rejected('not-exact-%d-%d' % (declaration['contextLimit'], declaration['outputLimit']), declaration=declaration)
        self.case('exact-declaration-strict-types-overflow-negative-stale', strict)

        def limits():
            for window, output in ((16384, 0), (0, 1024), (2**31 - 1, 0), (0, 2**31 - 1), (16384, 1024)):
                self.edit(dict(**({'deploymentLimit': window} if window else {}),
                    **({'outputLimit': output} if output else {})),
                    remove=tuple(k for k, n in (('deploymentLimit', window), ('outputLimit', output)) if not n))
                self.confirm()
            row = self.row()
            caps = Caps(row['contextLimit'], row['deploymentLimit'], 0, 4194304,
                min(row['outputLimit'], row['advertisedOutputLimit'], 65536), 65536, 128)
            result = Range()
            require(self.lib.dc_context_budget_with_input_limit(C.byref(caps), row['inputLimit'], C.byref(result)) == 0)
            require(result.maximum == min(row['contextLimit'], row['deploymentLimit'], 4194304), result.maximum)
            require(result.output == min(row['outputLimit'], row['advertisedOutputLimit'], 65536), result.output)
            require(self.row()['capabilitiesRecord'] == service, 'Service record changed with declarations')
        self.case('zero-absent-int32-boundaries-and-existing-arithmetic-intersection', limits)

        def declaration_edits():
            self.edit(dict(deploymentLimit=8192))
            self.invalidated()
            self.edit(dict(deploymentLimit=16384))
            self.invalidated()  # Old values returning cannot reactivate the old receipt.
            self.confirm()
            self.edit(dict(outputLimit=512))
            self.invalidated()
            self.edit(dict(outputLimit=1024))
            self.invalidated()
            self.confirm()
            record = copy.deepcopy(self.row()['deploymentCapabilitiesRecord'])
            self.edit(dict(name='Display-only rename'))
            require(self.row()['deploymentCapabilitiesRecord'] == record)
        self.case('declaration-edit-invalidation-no-revival-display-rename', declaration_edits)

        def routes():
            variants = [('endpoint', self.base['endpoint'] + '/changed'), ('model', 'different-model'),
                ('protocolName', 'ollama'), ('authentication', 'bearer'),
                ('credentialID', 'public-fixture-reference'), ('credentialRevision', 7)]
            for key, value in variants:
                before = self.registry()
                old = self.row(before)
                changed = self.edit({key: value})
                self.invalidated()
                self.rejected('stale-route-' + key, revision=before['revision'],
                    declaration=dict(contextLimit=old.get('deploymentLimit', 0), outputLimit=old.get('outputLimit', 0)))
                restored = copy.deepcopy(self.base)
                restored['name'] = old['name']
                self.save([restored], changed)
                self.invalidated()
                self.observe()  # Only after restoring authentication=none. No vault/secret lookup.
                self.confirm()
        self.case('route-model-protocol-auth-reference-invalidation-no-old-route-revival', routes)

        def versions():
            record = copy.deepcopy(self.row()['deploymentCapabilitiesRecord'])
            self.observe()  # New GET with unchanged known revisions is not deployment change.
            require(self.row()['deploymentCapabilitiesRecord'] == record)
            for key in ('model_revision', 'tokenizer_revision'):
                old = self.catalog[key]
                self.catalog[key] = old + '-changed'
                self.observe()
                self.invalidated()
                self.catalog[key] = old
                self.observe()
                self.invalidated()  # Even matching old revisions cannot revive confirmation.
                self.confirm()
        self.case('unchanged-refresh-keeps-confirmation-known-version-changes-invalidate', versions)

        def rollback():
            self.edit(dict(deploymentLimit=12000))
            self.invalidated()
            triggers = [
                "CREATE TRIGGER owned_deployment_abort BEFORE INSERT ON configuration_model_deployments BEGIN SELECT RAISE(ABORT,'owned deployment fault');END",
                "CREATE TRIGGER owned_deployment_abort BEFORE UPDATE ON configuration_registry BEGIN SELECT RAISE(ABORT,'owned registry fault');END"]
            for i, trigger in enumerate(triggers):
                self.sql(trigger)
                try:
                    self.rejected('storage-rollback-%d' % i)
                finally:
                    self.sql('DROP TRIGGER owned_deployment_abort')
            self.confirm()
        self.case('record-and-registry-transaction-faults-rollback-persisted-snapshot', rollback)

        def snapshots():
            registry = self.registry()
            before = self.snapshot()
            readonly = self.take(self.lib.dc_read_view(bytes(self.data), packed(dict(op='config.list'))))
            require(readonly.get('ok') is True and readonly['data'] == registry, readonly, registry)
            require(self.snapshot() == before, 'read-only projection wrote storage')
            denied = self.take(self.lib.dc_read_view(bytes(self.data), packed(dict(op='config.confirmDeployment', id='owned-deployment'))))
            require(denied.get('ok') is False and self.snapshot() == before, denied)
            self.lib.dc_close(self.store)
            self.store = None
            self.store = self.lib.dc_open(bytes(self.data))
            require(self.store, 'reopen')
            self.db = C.cast(self.store, C.POINTER(P))[0]
            require(self.registry() == registry, 'reopen lost/rewrote confirmation')
        self.case('readonly-reply-no-activation-reopen-preserves-exact-receipt', snapshots)

        def cleanup_rows():
            # Deletes only profiles in this isolated root, via canonical config API.
            self.save([])
            require(not self.rows('SELECT * FROM configuration_model_deployments'))
            require(not self.rows('SELECT * FROM configuration_model_capabilities'))
        self.case('own-profile-delete-cleans-both-tables', cleanup_rows)
        require(all(x['method'] == 'GET' and not x.get('authorization') for x in self.http), self.http)
        require(sha(self.sdk.read_bytes()) == self.sdk_hash, 'SDK changed during test')
        self.write('summary.json', dict(pass_=True, cases=self.cases, SDK=self.sdk_hash,
            HTTP=self.http, scope='Actual facade, loopback GET and owned SQLite only; no native/real service/model POST'))

    def close(self):
        if self.server:
            self.server.shutdown()
            self.server.server_close()
        if self.store:
            self.lib.dc_close(self.store)
            self.store = None


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('sdk', type=Path)
    parser.add_argument('--stage', type=Path, required=True)
    parser.add_argument('--sdk-ready', action='store_true', help='Parent explicitly declared this SDK stable and ready')
    parser.add_argument('--expect-sdk-sha256')
    args = parser.parse_args()
    require(args.sdk_ready, 'No SDK execution before parent SDK-ready')
    stage = args.stage.resolve(strict=True)
    require(stage.name == 'c-tests' and (stage/'OWNER').is_file(), 'Owned c-tests child required')
    require(ROOT/'build' in stage.parents, 'Stage must be under this checkout build/')
    sdk = args.sdk.resolve(strict=True)
    if args.expect_sdk_sha256:
        require(sha(sdk.read_bytes()) == args.expect_sdk_sha256, 'Unexpected SDK identity')
    fixture = None
    try:
        fixture = Fixture(sdk, stage)
        print('OWNED_RUN_ROOT=' + str(fixture.root), flush=True)
        fixture.checks()
        print('PASS actual C deployment confirmation: strict exact declarations, origin forgery/RPC denial, independent service/deployment facts, durable invalidation, GET refresh, rollback, readonly/reopen and own-profile cleanup')
    finally:
        if fixture:
            fixture.close()


if __name__ == '__main__':
    main()
