"""Exercise the index driver with a deterministic local embedding callback."""

import ctypes as C
import json
import os
from pathlib import Path
import sys
import tempfile

sdk = C.CDLL(str(Path(sys.argv[1]).resolve()))
P, S, I = C.c_void_p, C.c_char_p, C.c_int
for name, args, result in (
    ('dc_open', [S], P), ('dc_close', [P], None), ('dc_free', [P], None),
    ('dc_bind_identity', [P, S], I), ('dc_knowledge_call', [P, S], P),
    ('dc_workspace_request', [P, S], P), ('dc_knowledge_vector_call', [P, S], P),
):
    fn = getattr(sdk, name)
    fn.argtypes, fn.restype = args, result


class Binding(C.Structure):
    _fields_ = [('enabled', I), ('model', S), ('generation', C.c_int64),
                ('dimensions', C.c_size_t)]


Request = C.CFUNCTYPE(P, P, I, S)
Release = C.CFUNCTYPE(None, P, P)
Embed = C.CFUNCTYPE(I, P, C.POINTER(Binding), S, C.POINTER(C.c_double))
Cancel = C.CFUNCTYPE(I, P)


class Callbacks(C.Structure):
    _fields_ = [('request', Request), ('release', Release), ('embed', Embed), ('cancelled', Cancel)]


(DISABLED, IDLE, SEEDED, PUBLISHED, REMOVED, PAUSED, CANCELLED, STALE,
 QUOTA, EMBED_FAILED, STORE_FAILED, INVALID) = range(12)
sdk.dc_knowledge_index_tick.argtypes = [C.POINTER(Binding), C.POINTER(Callbacks), P]
sdk.dc_knowledge_index_tick.restype = I


def call(store, api, op, error=None, **fields):
    response = api(store, json.dumps(dict(op=op, **fields)).encode())
    assert response, op
    try:
        result = json.loads(C.string_at(response))
    finally:
        sdk.dc_free(response)
    if error:
        assert result == {'ok':False, 'error':error}, result
    else:
        assert result['ok'], (op, result)
    return result.get('data')


def graph(store, op, **fields):
    return call(store, sdk.dc_knowledge_call, op, **fields)


def vector(store, op, **fields):
    return call(store, sdk.dc_knowledge_vector_call, op, **fields)


def add(store, name):
    return graph(store, 'knowledge.add', id=name, name=name, text='Local document ' + name,
                 scope='global', scopeID='')


class Driver:
    def __init__(self, store):
        self.store = store
        self.mode = 'ok'
        self.cancelled = False
        self.actions = []
        self.seen = []
        self.effect = None
        self.errors = []
        self.live_buffers = set()
        self.callbacks = Callbacks(Request(self.request), Release(self.release),
                                   Embed(self.embed), Cancel(lambda _: self.cancelled))

    def request(self, _, is_vector, raw):
        message = json.loads(raw)
        self.actions.append(message['op'])
        api = sdk.dc_knowledge_vector_call if is_vector else sdk.dc_knowledge_call
        response = api(self.store, raw)
        if response:
            self.live_buffers.add(response)
        return response

    def release(self, _, response):
        self.live_buffers.remove(response)
        sdk.dc_free(response)

    def embed(self, _, binding, text, output):
        try:
            assert not self.live_buffers
            self.seen.append((binding.contents.model, binding.contents.generation, text))
            if self.effect:
                self.effect()
            if self.mode == 'failure':
                return 0
            output[0] = -1.0
            if self.mode != 'partial':
                output[1] = 0.5
            return 1
        except BaseException as error:
            self.errors.append(error)
            return 0

    def tick(self, expected, binding, *, without_model=False):
        self.actions.clear()
        callbacks = self.callbacks
        if without_model:
            callbacks = Callbacks(callbacks.request, callbacks.release, Embed(), callbacks.cancelled)
        result = sdk.dc_knowledge_index_tick(C.byref(binding), C.byref(callbacks), None)
        assert not self.errors and not self.live_buffers, self.errors
        assert result == expected, (result, expected, self.actions)


def open_store(path, principal):
    store = sdk.dc_open(os.fsencode(path))
    assert store and sdk.dc_bind_identity(store, principal)
    return store


def read(store, doc, **fields):
    return vector(store, 'read', **dict(dict(node=doc+':chunk:0', scope='global', scopeID=''), **fields))


with tempfile.TemporaryDirectory(prefix='dunlin-index-driver-') as tmp:
    root = Path(tmp)
    data, other, work = root/'data', root/'other', root/'work'
    for directory in (data, other, work):
        directory.mkdir(mode=0o700)
    store = open_store(data, b'principal')
    separate = open_store(other, b'other-principal')
    driver = Driver(store)
    binding = Binding(1, b'fixture/adapter@1', 1, 2)
    settings = dict(model=binding.model.decode(), dimensions=binding.dimensions)
    try:
        # Prior data is enrolled in fixed batches, even if no normal writes occur.
        for index in range(24):
            add(store, f'doc-{index:02d}')
        driver.tick(DISABLED, Binding(0, None, 0, 0))
        assert not driver.actions and not driver.seen
        driver.tick(DISABLED, binding)
        assert driver.actions == ['knowledge.index.status']
        vector(store, 'configure', **settings)
        driver.tick(STALE, Binding(1, b'fixture/wrong@1', 1, 2))
        assert graph(store, 'knowledge.index.status')['scanAfter'] == 32
        driver.tick(STALE, Binding(1, binding.model, 2, 2))
        driver.tick(INVALID, binding, without_model=True)
        assert not driver.seen
        state = graph(store, 'knowledge.index.status')
        assert state['scanAfter'] == state['scanUntil'] == 48

        # Missing or malformed coefficients never acknowledge or log source data.
        job = vector(store, 'next')
        for mode in ('failure', 'partial'):
            driver.mode = mode
            driver.tick(EMBED_FAILED, binding)
            assert vector(store, 'next') == job and 'commit' not in driver.actions
        driver.mode = 'ok'
        assert driver.seen[-1] == (binding.model, 1, b'Local document doc-00')
        driver.cancelled = True
        driver.tick(CANCELLED, binding)
        assert not driver.actions
        driver.cancelled = False
        driver.effect = lambda: setattr(driver, 'cancelled', True)
        driver.tick(CANCELLED, binding)
        assert vector(store, 'next') == job and 'commit' not in driver.actions
        driver.cancelled = False
        driver.effect = lambda: graph(store, 'knowledge.index.pause', value=True)
        driver.tick(PAUSED, binding)
        driver.effect = None
        count = len(driver.seen)
        driver.tick(PAUSED, binding)
        assert len(driver.seen) == count
        graph(store, 'knowledge.index.pause', value=False)
        vector(store, 'quota', bytes=1)
        driver.tick(QUOTA, binding)
        assert vector(store, 'next') == job
        vector(store, 'quota', bytes=4096)

        sdk.dc_close(store)
        store = open_store(data, b'principal')
        driver.store = store
        assert vector(store, 'next') == job
        driver.tick(PUBLISHED, binding)
        assert read(store, 'doc-00')['vector'] == [-1, 0.5]
        print('PASS explicit local binding, pause, cancel, failed inference, quota and durable retry')

        call(store, sdk.dc_workspace_request, 'projects.create', id='scope', name='Scope',
             path=str(work), instructions='', model='', policy='noTools', context=[])
        moving = add(store, 'moving')
        scoped = dict(scope='project', scopeID='scope')
        for index in range(1,24):
            count = len(driver.seen)
            driver.tick(PUBLISHED, binding)
            assert len(driver.seen) == count+1 and driver.actions.count('knowledge.index.seed') <= 1
            assert read(store, f'doc-{index:02d}')['vector'] == [-1, 0.5]
        assert graph(store, 'knowledge.index.status')['scanAfter'] == 48
        driver.effect = lambda: graph(store, 'knowledge.move', id='moving',
                                      revision=moving['revision'], **scoped)
        driver.tick(STALE, binding)
        driver.effect = None
        read(store, 'moving', error='vector_not_found')
        read(store, 'moving', error='vector_not_found', **scoped)

        for index in range(34):
            graph(separate, 'memory.create', id=f'proposed-{index}', subject='other-principal',
                  kind='fact', scope='global', scopeID='', text='Unconfirmed fixture')
        vector(separate, 'configure', **settings)
        alternate = Driver(separate)
        alternate.tick(SEEDED, binding)
        assert graph(separate, 'knowledge.index.status')['scanAfter'] == 32
        alternate.tick(SEEDED, binding)
        alternate.tick(IDLE, binding)
        assert not alternate.seen
        add(separate, 'other')
        other_job = vector(separate, 'next')
        # Rotate the host routing after inference began. An exact ticket from
        # one store cannot settle work even when generation and job agree.
        driver.effect = lambda: setattr(driver, 'store', separate)
        driver.tick(STALE, binding)
        assert vector(separate, 'next') == other_job
        driver.store = store
        driver.effect = None
        driver.tick(PUBLISHED, binding)
        assert read(store, 'moving', **scoped)['vector'] == [-1, 0.5]
        driver.tick(IDLE, binding)
        published = graph(store, 'knowledge.list', scope='project', scopeID='scope')['rows'][0]
        graph(store, 'knowledge.remove', id='moving', revision=published['revision'])
        count = len(driver.seen)
        driver.tick(REMOVED, binding, without_model=True)
        assert len(driver.seen) == count and vector(store, 'next') == {}
        print('PASS bounded seeding, stale source, cross-store late result and remove-only work')
    finally:
        sdk.dc_close(store)
        sdk.dc_close(separate)
