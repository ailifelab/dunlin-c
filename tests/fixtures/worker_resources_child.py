"""Trusted worker port fixture. It receives synthetic bytes only."""
import base64
import hashlib
import json
import os
import sys
import time

nonce = os.environ['DUNLIN_WORKER_NONCE']
socket = os.fdopen(int(os.environ['DUNLIN_NATIVE_FD']), 'r+b', buffering=0) if 'DUNLIN_NATIVE_FD' in os.environ else None
sequence = 0


def frame(method, arguments):
    global sequence
    sequence += 1
    request = dict(protocol='dunlin.native.call', major=1, nonce=nonce, sequence=sequence,
                   rpcId=rpc, method=method, arguments=arguments)
    pending = memoryview((json.dumps(request) + '\n').encode())
    while pending:
        pending = pending[socket.write(pending):]
    line = bytes()
    while not line.endswith(b'\n'):
        chunk = socket.read(4096)
        if not chunk:
            raise RuntimeError('channel closed')
        line += chunk
    response = json.loads(line)
    assert response['rpcId'] == rpc and response['sequence'] == sequence and response['nonce'] == nonce
    return response['result']


def run(params):
    mode = params['mode']
    if mode == 'ping':
        return {'ping': True}
    if mode == 'reuse':
        return frame('resources.readChunk', dict(handle=params['handle'], owner=params['owner'], offset=0, length=4))
    scope = params['dunlinResources']
    opts = dict(handle=scope['handles'][0]['handle'], owner=scope['owner'])
    if mode == 'expire':
        time.sleep(.15)
        return frame('resources.readChunk', dict(opts, offset=0, length=10))
    if mode == 'kill':
        first = frame('resources.readChunk', dict(opts, offset=0, length=9))
        assert first['ok']
        os._exit(27)
    if mode == 'cancel':
        first = frame('resources.readChunk', dict(opts, offset=0, length=9))
        assert first['ok']
        frame('fixture.cancel', {})
        time.sleep(5)

    forged = frame('resources.readChunk', dict(opts, handle='0' * 32, offset=0, length=1))
    cross = frame('resources.readChunk', dict(opts, owner='other', offset=0, length=1))
    invalid = frame('resources.readChunk', dict(opts, offset=-1, length=1))
    big = frame('resources.readChunk', dict(opts, offset=0, length=98305))
    assert all(x['error'] == 'worker_resource_unavailable' for x in (forged, cross))
    assert all('data' not in x for x in (forged, cross, invalid, big))
    assert invalid['error'] == big['error'] == 'invalid_worker_resource_range'
    digest = hashlib.sha256()
    offset = 0
    total = scope['handles'][0]['bytes']
    while offset < total:
        result = frame('resources.readChunk', dict(opts, offset=offset, length=98304))
        data = result['data']
        assert result['ok'] and data['offset'] == offset and data['totalBytes'] == total
        raw = base64.b64decode(data['base64'], validate=True)
        digest.update(raw)
        offset += len(raw)
        assert offset == data['nextOffset']
    terminal = frame('resources.readChunk', dict(opts, offset=offset, length=1))
    assert terminal['ok'] and not terminal['data']['base64'] and terminal['data']['nextOffset'] == offset
    released = frame('resources.release', opts)
    duplicate = frame('resources.release', opts)
    assert released['ok'] and not duplicate['ok'] and 'data' not in released and 'data' not in duplicate
    assert not frame('resources.readChunk', dict(opts, offset=0, length=4))['ok']
    other = dict(opts, handle=scope['handles'][1]['handle'])
    assert frame('resources.readChunk', dict(other, offset=0, length=1))['data']['totalBytes'] == 0
    return dict(hash=digest.hexdigest(), handle=other['handle'], owner=opts['owner'])


def send(payload):
    sys.stdout.write(json.dumps(payload) + '\n')
    sys.stdout.flush()


send(dict(protocol='dunlin.worker', major=1, nonce=nonce, methods=['test']))
for line in sys.stdin:
    incoming = json.loads(line)
    rpc = incoming['id']
    send(dict(jsonrpc='2.0', id=rpc, result=run(incoming['params'])))
