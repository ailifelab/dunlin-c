"""Opt-in live smoke using only listed, account-free Our Free Model routes."""
import argparse
import ctypes as C
import http.client
import http.server
import json
import os
from pathlib import Path
import re
import tempfile
import time
from urllib.parse import urlsplit

from desktop_our_free_model import SDK, fixture_key, read, server, wire, wire_sdk


PUBLIC_MODELS = (
    'deepseek-v4.1-flash-free', 'glm-5.3-flash-free',
    'mimo-v2.6-flash-free', 'space-bunny-free',
)
KILO_MODELS = (
    'nvidia/nemotron-3.5-lightning:free', 'liquid/lfm-3-1.7b:free',
    'inclusionai/ling-3.2-flash:free', 'kilo-auto/free',
)
PROMPT = 'Reply with exactly: OFM_OK'


def emit(**result):
    print(json.dumps(result, sort_keys=True), flush=True)


def direct_status(endpoint, key, model):
    target = urlsplit(endpoint.decode())  # The C importer already checked exact loopback.
    connection = http.client.HTTPConnection(target.hostname, target.port, timeout=25)
    try:
        connection.request('POST', target.path + '/chat/completions', wire(dict(
            model=model, messages=[dict(role='user', content=PROMPT)], stream=False)),
            {'Authorization': 'Bearer ' + key.decode(), 'Content-Type': 'application/json'})
        response = connection.getresponse()
        reason = None
        if response.status >= 400:
            payload = response.read(16384).decode('utf-8', errors='replace')
            for label, pattern in (
                ('dns', r'ENOTFOUND|EAI_AGAIN'),
                ('tls', r'CERT_|SELF_SIGNED|certificate'),
                ('connect', r'ECONNREFUSED|ECONNRESET|ETIMEDOUT|fetch failed'),
                ('quota', r'FreeUsageLimitError|usage limit|rate limit'),
                ('region', r'RegionError|not available in your country'),
                ('upstream_model_unavailable', r'model is unavailable|model not found'),
            ):
                if re.search(pattern, payload, re.IGNORECASE):
                    reason = label
                    break
        return {'http_status': response.status, 'category': reason}
    except (OSError, http.client.HTTPException):
        return {'http_status': None, 'category': 'loopback_transport'}
    finally:
        connection.close()


def retry_completion(sdk, db, chat, endpoint, secret, model):
    # The only upstream target is the loopback URL returned by the C importer.
    # Both requests must have the same fixed prompt and normalized payload.
    upstream = urlsplit(endpoint.decode())
    bearer = 'Bearer ' + secret.decode()
    statuses = []
    payloads = []
    retry_events = []

    class OneFault(http.server.BaseHTTPRequestHandler):
        def log_message(self, *_):
            pass

        def do_POST(self):
            length = int(self.headers.get('Content-Length', '0'))
            if self.path != '/v1/chat/completions' or not 0 < length <= 65536 or len(payloads) >= 2:
                self.send_error(400)
                return
            if self.headers.get('Authorization') != bearer:
                self.send_error(401)
                return
            body = self.rfile.read(length)
            request = json.loads(body)
            if (request.get('model') != model or request.get('stream') or request.get('tools') or
                    request.get('messages', [])[-1:] != [dict(role='user', content=PROMPT)] or
                    (payloads and payloads[0] != request)):
                self.send_error(400)
                return
            payloads.append(request)
            if len(payloads) == 1:
                statuses.append(503)
                self.send_response(503)
                self.send_header('Retry-After', '1')
                self.send_header('Content-Length', '0')
                self.end_headers()
                return
            connection = http.client.HTTPConnection(upstream.hostname, upstream.port, timeout=28)
            try:
                connection.request('POST', upstream.path + '/chat/completions', body,
                                   {'Authorization': bearer, 'Content-Type': 'application/json'})
                response = connection.getresponse()
                gateway_status = response.status
                data = response.read(1 << 20)
            except (OSError, http.client.HTTPException):
                gateway_status, data = None, b''
            finally:
                connection.close()
            statuses.append(gateway_status)
            self.send_response(gateway_status or 502)
            self.send_header('Content-Type', 'application/json')
            self.send_header('Content-Length', str(len(data)))
            self.end_headers()
            self.wfile.write(data)

    event = C.CFUNCTYPE(None, C.c_void_p, C.c_char_p, C.c_char_p)

    @event
    def record(_, name, data):
        if name in (b'model.retry.scheduled', b'model.retry.started'):
            step = json.loads(data)
            retry_events.append((name.decode(), step['attempt'], step['delay_ms']))

    class Hooks(C.Structure):
        _fields_ = [('user', C.c_void_p), ('event', event),
                    ('approve', C.c_void_p), ('cancelled', C.c_void_p)]

    hooks = Hooks(None, record, None, None)
    with server(OneFault) as peer:
        route = dict(endpoint='http://127.0.0.1:{}/v1'.format(peer.server_port),
                     protocolName='chat', authentication='bearer')
        policy = dict(mode='normal', maxRetries=1)
        revision = sdk.get(db, 'config.list')['revision']
        registry = sdk.get(db, 'config.save', revision=revision,
                           providers=[dict(route, id='owned-ofm', name='OFM retry', retryPolicy=policy)],
                           models=[dict(route, id='owned-model', name='Public free model',
                                        providerID='owned-ofm', model=model, maxOutput=64)])
        config = sdk.get(db, 'config.model', id='owned-model', revision=registry['revision'])
        assert config['desktop_retry_policy'] == policy
        request = wire(dict(config, stream=False, desktop_tools='noTools', task_timeout_ms=35000))
        result = sdk.take(sdk.lib.dc_run_with_secret(db, chat, request, PROMPT.encode(),
                                                   C.byref(hooks), secret))
    expected = [('model.retry.scheduled', 1, 1000), ('model.retry.started', 1, 1000)]
    dispatched = len(payloads) == 2 and len(statuses) == 2 and statuses[0] == 503 and retry_events == expected
    emit(check='retry_transport', model=model, dispatched=dispatched, requests=len(payloads),
         injected_http_status=statuses[0] if statuses else None,
         gateway_http_status=statuses[1] if len(statuses) == 2 else None, events=retry_events)
    return result, dispatched and statuses[1] == 200


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('sdk')
    parser.add_argument('settings', type=Path)
    parser.add_argument('scratch', type=Path)
    parser.add_argument('--base-url')
    parser.add_argument('--retry-recovery', action='store_true',
                        help='Inject one 503 before each real free gateway completion')
    parser.add_argument('--model', action='append', choices=PUBLIC_MODELS + KILO_MODELS,
                        help='Select a public free model from the gateway catalog (repeat up to three times)')
    args = parser.parse_args()
    if args.model and (not 2 <= len(args.model) <= 3 or len(set(args.model)) != len(args.model)):
        parser.error('--model requires two or three distinct free models')
    sdk = SDK(args.sdk)
    wire_sdk(sdk)
    override = args.base_url.encode() if args.base_url else None
    deadline = time.monotonic() + 20
    while True:
        status, endpoint, secret = read(sdk, args.settings, override)
        if status == 0 or time.monotonic() >= deadline:
            break
        time.sleep(0.25)
    emit(check='settings', import_status=status)
    if status != 0:
        return 1
    config = dict(base_url=endpoint.decode(), protocol='chat', desktop_auth='bearer')
    invalid_secret = fixture_key().encode()
    deadline = time.monotonic() + 15
    while True:
        invalid = sdk.take(sdk.lib.dc_list_models(wire(config), invalid_secret, None))
        if invalid.get('httpStatus') or time.monotonic() >= deadline:
            break
        time.sleep(0.25)
    emit(check='invalid_bearer', http_status=invalid.get('httpStatus'))
    if invalid.get('ok') or invalid.get('httpStatus') != 401:
        return 1
    start = time.monotonic()
    deadline = start + 45
    while True:
        listed = sdk.take(sdk.lib.dc_list_models(wire(config), secret, None))
        model_ids = {row['id'] for row in listed.get('models', [])}
        candidates = [model for model in PUBLIC_MODELS if model in model_ids]
        kilo = [model for model in KILO_MODELS if model in model_ids]
        elapsed = time.monotonic() - start
        ready = set(args.model).issubset(model_ids) if args.model else (
            len(kilo) >= 2 or (len(candidates) >= 2 and elapsed >= 12))
        if ready or time.monotonic() >= deadline:
            break
        time.sleep(2)
    emit(check='authenticated_catalog', ok=listed.get('ok'),
         http_status=listed.get('httpStatus'), models=candidates + kilo)
    if not listed.get('ok') or (not args.model and not (candidates or kilo)):
        return 1

    selected = args.model or (candidates[:1] + kilo + candidates[1:])[:3]
    required = len(args.model) if args.model else 2
    successes = 0
    with tempfile.TemporaryDirectory(prefix='ofm-probe-', dir=args.scratch) as temp:
        root = Path(temp)
        work = root / 'work'
        state = root / 'state'
        work.mkdir(mode=0o700)
        state.mkdir(mode=0o700)
        db = sdk.lib.dc_open(os.fsencode(state))
        if not db:
            emit(check='desktop_state', opened=False)
            return 1
        try:
            for index, model in enumerate(selected, 1):
                if model not in model_ids:
                    emit(check='completion', model=model, completed=False, matched=False,
                         reason='not_in_catalog')
                    continue
                chat = ('ofm-smoke-{}'.format(index)).encode()
                if not sdk.lib.dc_add_chat(db, chat, model.encode(), os.fsencode(work)):
                    emit(check='desktop_chat', model=model, opened=False)
                    return 1
                if args.retry_recovery:
                    result, retry_verified = retry_completion(sdk, db, chat, endpoint, secret, model)
                else:
                    request = wire(dict(config, model=model, stream=False, desktop_tools='noTools'))
                    result = sdk.take(sdk.lib.dc_run_with_secret(
                        db, chat, request, PROMPT.encode(), None, secret))
                    retry_verified = True
                completed = result.get('status') == 'completed'
                text = result.get('text') or ''
                matched = text.strip() == 'OFM_OK'
                error_http = None if completed else re.search(r'\bHTTP[ :]+([1-5][0-9]{2})\b', text)
                emit(check='completion', model=model, completed=completed, matched=matched)
                if error_http:
                    emit(check='desktop_http_error', model=model, http_status=int(error_http[1]))
                if index == 1 and not completed and not args.retry_recovery:
                    emit(check='direct_gateway_diagnostic', model=model,
                         **direct_status(endpoint, secret, model))
                successes += completed and matched and retry_verified
                if successes == required:
                    break
        finally:
            sdk.lib.dc_close(db)
    return 0 if successes == required else 1


if __name__ == '__main__':
    raise SystemExit(main())
