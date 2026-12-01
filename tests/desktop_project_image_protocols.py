"""Observe project-generated image pixels and their paired tool receipts on real codec requests."""
import base64
import ctypes as C
import hashlib
import http.server
import json
import os
from pathlib import Path
import socketserver
import struct
import sys
import tempfile
import threading
import zlib

sdk = C.CDLL(str(Path(sys.argv[1]).resolve()))
codec = sys.argv[2]
P, S = C.c_void_p, C.c_char_p
for name, args, result in (
    ('dc_open', [S], P), ('dc_close', [P], None), ('dc_free', [P], None),
    ('dc_add_chat', [P, S, S, S], C.c_int), ('dc_run', [P, S, S, S, P], P),
    ('dc_messages', [P, S], P), ('dc_read_view', [S, S], P),
):
    function = getattr(sdk, name)
    function.argtypes, function.restype = args, result


def png(rgb):
    def chunk(name, data):
        return (struct.pack('>I', len(data)) + name + data
                + struct.pack('>I', zlib.crc32(name + data)))
    return (b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', 1, 1, 8, 6, 0, 0, 0))
            + chunk(b'IDAT', zlib.compress(b'\0' + rgb + b'\xff')) + chunk(b'IEND', b''))


normalize_from = Path(sys.argv[3]) if len(sys.argv) > 3 else None
images = ([(normalize_from/name).read_bytes() for name in ('sample.webp','sample.gif')]
          if normalize_from else [png(b'\x17\x2a\x63'), png(b'\x25\x41\x67')])
files = ['image-0', 'note.txt', 'image-1']
names = ['read_image', 'read', 'read_image']
arguments = [dict(file_path=path) for path in files]
call_ids = ['owned-image-0', 'owned-note', 'owned-image-1']
requests = []
errors = []
answer = 'Observed project image fixture'


def response(calls):
    entries = list(zip(names, arguments, call_ids)) if calls else []
    if codec == 'responses':
        output = [dict(type='function_call', id='item-'+call, call_id=call, name=name,
                       arguments=json.dumps(args), status='completed') for name, args, call in entries]
        if not calls:
            output = [dict(type='message', id='done', role='assistant', status='completed',
                           content=[dict(type='output_text', text=answer, annotations=[])])]
        return dict(id='response', status='completed', output=output)
    if codec == 'anthropic':
        blocks = [dict(type='tool_use', id=call, name=name, input=args) for name, args, call in entries]
        return dict(id='message', type='message', role='assistant',
                    content=blocks if calls else [dict(type='text', text=answer)],
                    stop_reason='tool_use' if calls else 'end_turn')
    if codec == 'ollama':
        message = dict(role='assistant', content='' if calls else answer)
        if calls:
            message['tool_calls'] = [dict(function=dict(index=i, name=name, arguments=args))
                                     for i, (name, args, _) in enumerate(entries)]
        return dict(model='owned', message=message, done=True, done_reason='stop')
    if codec == 'gemini':
        parts = [dict(functionCall=dict(name=name, args=args)) for name, args, _ in entries]
        return dict(candidates=[dict(content=dict(role='model', parts=parts if calls else [dict(text=answer)]),
                                     finishReason='STOP')])
    message = dict(role='assistant', content=None if calls else answer)
    if calls:
        message['tool_calls'] = [dict(type='function', id=call, function=dict(name=name, arguments=json.dumps(args)))
                                 for name, args, call in entries]
    return dict(choices=[dict(index=0, message=message, finish_reason='tool_calls' if calls else 'stop')])


class Peer(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        try:
            requests.append(json.loads(self.rfile.read(int(self.headers['Content-Length']))))
            payload = json.dumps(response(len(requests) == 1)).encode()
            self.send_response(200)
            self.send_header('Content-Type', 'application/json')
            self.send_header('Content-Length', str(len(payload)))
            self.end_headers()
            self.wfile.write(payload)
        except Exception as error:
            errors.append(repr(error))
            self.send_error(500)


class Server(socketserver.ThreadingMixIn, http.server.HTTPServer):
    daemon_threads = True


def decode_url(url):
    prefix, body = url.split(',', 1)
    assert prefix == 'data:image/png;base64'
    return base64.b64decode(body, validate=True)


def projected(request):
    found = []
    if codec == 'responses':
        for row in request['input']:
            if row.get('type') == 'function_call_output':
                found.append(('tool', row.get('call_id'), json.loads(row['output'])))
            content = row.get('content')
            for part in content if isinstance(content, list) else []:
                if part.get('type') == 'input_image':
                    assert row.get('role') == 'user'
                    found.append(('image', decode_url(part['image_url'])))
    elif codec == 'gemini':
        for row in request['contents']:
            for part in row['parts']:
                if 'functionResponse' in part:
                    value = part['functionResponse']
                    found.append(('tool', value['name'], json.loads(value['response']['output'])))
                if 'inlineData' in part:
                    assert row['role'] == 'user' and part['inlineData']['mimeType'] == 'image/png'
                    found.append(('image', base64.b64decode(part['inlineData']['data'], validate=True)))
    else:
        for row in request['messages']:
            role, content = row['role'], row.get('content', [])
            if role == 'tool':
                found.append(('tool', row.get('tool_call_id', row.get('tool_name')), json.loads(content)))
            if codec == 'ollama':
                for image in row.get('images', []):
                    assert role == 'user'
                    found.append(('image', base64.b64decode(image, validate=True)))
                continue
            if not isinstance(content, list):
                continue
            for part in content:
                if part['type'] == 'tool_result':
                    found.append(('tool', part['tool_use_id'], json.loads(part['content'])))
                if part['type'] == 'image_url':
                    assert role == 'user'
                    found.append(('image', decode_url(part['image_url']['url'])))
                if part['type'] == 'image':
                    assert role == 'user' and part['source']['media_type'] == 'image/png'
                    found.append(('image', base64.b64decode(part['source']['data'], validate=True)))
    return found


def take(raw):
    assert raw
    try:
        return json.loads(C.string_at(raw))
    finally:
        sdk.dc_free(raw)


with tempfile.TemporaryDirectory(prefix='owned-project-image-protocol-') as folder, Server(('127.0.0.1', 0), Peer) as peer:
    root = Path(folder)
    state, project = root/'state', root/'project'
    state.mkdir(mode=0o700)
    project.mkdir(mode=0o700)
    for index, data in enumerate(images):
        (project/('image-' + str(index))).write_bytes(data)
    (project/'note.txt').write_text('paired source', encoding='utf-8')
    thread = threading.Thread(target=peer.serve_forever, daemon=True)
    thread.start()
    db = sdk.dc_open(os.fsencode(state))
    assert db
    try:
        assert sdk.dc_add_chat(db, b'fixture', b'Fixture', os.fsencode(project))
        config = dict(protocol=codec, base_url='http://127.0.0.1:{}/v1'.format(peer.server_port),
                      model='owned', stream=False, max_tokens=512, desktop_tools='readOnly',
                      desktop_input_modalities=['text', 'image'])
        result = take(sdk.dc_run(db, b'fixture', json.dumps(config).encode(), b'Read two images and a text file', None))
        assert result['status'] == 'completed' and result['text'] == answer and not errors, (codec, result, errors)
        assert len(requests) == 2
        found = projected(requests[-1])
        assert [entry[0] for entry in found] == ['tool', 'tool', 'tool', 'image', 'image'], (codec, found)
        projections = [entry[1] for entry in found[-2:]]
        if normalize_from:
            for source, mime, reply, png_bytes in zip(images, ('image/webp','image/gif'),
                                                       (found[0][2],found[2][2]),projections):
                assert reply['sourceImage']['mime'] == mime
                assert reply['sourceImage']['sha256'] == hashlib.sha256(source).hexdigest()
                assert reply['image']['sha256'] == hashlib.sha256(png_bytes).hexdigest()
        else:
            assert projections == images, codec
        if codec in ('chat', 'responses', 'anthropic'):
            assert [entry[1] for entry in found[:3]] == call_ids, found
        else:
            assert [entry[1] for entry in found[:3]] == names, found
        assert [entry[2]['path'] for entry in found[:3]] == files, found
        messages = take(sdk.dc_messages(db, b'fixture'))
        attachments = [row['attachment'] for row in messages if row.get('attachment')]
        assert len(attachments) == 2
        for digest, meta in zip(projections, attachments):
            reply = take(sdk.dc_read_view(os.fsencode(state), json.dumps(dict(op='attachments.read', chat='fixture',
                sequence=meta['sequence'], canonicalHash=meta['canonicalHash'])).encode()))
            assert reply['ok'] and decode_url(reply['data']['dataURL']) == digest
            assert meta['sha256'] == hashlib.sha256(digest).hexdigest()
    finally:
        sdk.dc_close(db)
        peer.shutdown()
        thread.join()
print('PASS {} actual read_image, paired tool results, two ordered pixel carriers and two durable attachments'.format(codec))
