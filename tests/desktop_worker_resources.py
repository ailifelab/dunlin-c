"""Real POSIX worker reads host-injected immutable fixture bytes by grant."""
import ctypes as C
import hashlib
import json
import os
from pathlib import Path
import sys
import tempfile

sdk = C.CDLL(str(Path(sys.argv[1]).resolve()))
required = 'dc_worker_call_with_resources'
if not hasattr(sdk, required):
    print('FAIL worker resource grant entry point missing')
    sys.exit(1)
P, S = C.c_void_p, C.c_char_p
Native = C.CFUNCTYPE(P, P, S, P)
Cancel = C.CFUNCTYPE(C.c_int, P)


class Hooks(C.Structure):
    _fields_ = [('user', P), ('event', P), ('approve', P), ('cancelled', Cancel)]


class Input(C.Structure):
    _fields_ = [('bytes', P), ('size', C.c_size_t), ('ttl_ms', C.c_uint64)]


for name, args, result in (
    ('dc_worker_open', [S, P, C.POINTER(P)], P),
    ('dc_worker_call_with_resources', [P, S, S, P, Native, P, S, C.POINTER(Input), C.c_size_t], P),
    ('dc_worker_call_native', [P, S, S, P, Native, P], P),
    ('dc_worker_close', [P], None), ('dc_worker_alive', [P], C.c_int), ('dc_free', [P], None),
):
    fn = getattr(sdk, name)
    fn.argtypes, fn.restype = args, result


def take(raw):
    assert raw
    try:
        return json.loads(C.string_at(raw))
    finally:
        sdk.dc_free(raw)


allocator = C.CDLL(None)
allocator.strdup.argtypes, allocator.strdup.restype = [S], P
requests = []
stopping = False


@Cancel
def cancelled(_):
    return int(stopping)


@Native
def callback(_, raw, _hooks):
    global stopping
    requests.append(json.loads(raw)['method'])
    stopping = True
    return allocator.strdup(b'{"ok": true}')


def error(response, code, state='not_started'):
    assert not response['ok'] and response['error'] == code and response['effectState'] == state, response


hooks = Hooks(None, None, None, cancelled)
with tempfile.TemporaryDirectory(prefix='dunlin-worker-resource-') as home:
    config = dict(executable=os.path.realpath(sys.executable),
                  args=[str(Path(__file__).parent.resolve() / 'fixtures' / 'worker_resources_child.py')],
                  home=home, nativeBridge=True, timeoutMs=5000)
    payload = bytes(range(256)) * 3130 + b'\xff\n\x00'
    buf = C.create_string_buffer(payload)
    owner = b'package.instance'
    pair = (Input * 2)(Input(C.addressof(buf), len(payload), 4500), Input(None, 0, 4500))

    def open_worker():
        failure = P()
        handle = sdk.dc_worker_open(json.dumps(config).encode(), None, C.byref(failure))
        assert handle, C.string_at(failure) if failure else None
        return handle

    worker = open_worker()

    def call(mode, inputs=None, count=0, package=owner, **fields):
        params = json.dumps(dict(mode=mode, **fields)).encode()
        return take(sdk.dc_worker_call_with_resources(worker, b'test', params, C.byref(hooks),
                                                       callback, None, package, inputs, count))

    try:
        def refused(input_value, code):
            error(call('valid', (Input * 1)(input_value), 1), code)
            assert sdk.dc_worker_alive(worker)
        refused(Input(C.addressof(buf), (8 << 20) + 1, 5), 'worker_resource_limit')
        refused(Input(None, 1, 5), 'invalid_worker_resource')
        error(call('valid', pair, 9), 'worker_resource_limit')
        error(call('valid', pair, 2, package=b''), 'invalid_worker_resource')
        error(call('valid', pair, 2, dunlinResources={}), 'invalid_worker_resource')
        stopping = True
        error(call('valid', pair, 2), 'cancelled')
        stopping = False
        assert call('ping')['data']['ping']

        response = call('valid', pair, 2)
        assert response['ok'] and response['data']['hash'] == hashlib.sha256(payload).hexdigest(), response
        old = dict(handle=response['data']['handle'], owner=response['data']['owner'])
        reuse = call('reuse', **old)
        error(reuse['data'], 'worker_resource_unavailable')
        reuse_granted = call('reuse', pair, 2, **old)
        error(reuse_granted['data'], 'worker_resource_unavailable')
        assert requests == []
        pair[0].ttl_ms = 35
        expired = call('expire', pair, 2)
        error(expired['data'], 'worker_resource_unavailable')
        pair[0].ttl_ms = 4500
        cancelled_effect = call('cancel', pair, 2)
        error(cancelled_effect, 'cancelled', 'unknown')
        assert not sdk.dc_worker_alive(worker)
        stopping = False
        error(call('valid', pair, 2), 'worker_unavailable')
        assert requests == ['fixture.cancel']
    finally:
        sdk.dc_worker_close(worker)

    worker = open_worker()
    try:
        error(call('reuse', **old)['data'], 'worker_resource_unavailable')
        crash = call('kill', pair, 2)
        assert not crash['ok'] and crash['effectState'] == 'unknown', crash
        assert not sdk.dc_worker_alive(worker)
    finally:
        sdk.dc_worker_close(worker)

    config['nativeBridge'] = False
    worker = open_worker()
    try:
        error(call('valid', pair, 2), 'worker_resource_channel_unavailable')
        assert call('ping')['data']['ping']
    finally:
        sdk.dc_worker_close(worker)
print('PASS actual child chunked exact bytes and handles; forged, released, expired, cancelled and restarted scopes disclose no more bytes')
