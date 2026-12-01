"""Observe read_image formats through the actual Desktop Agent, storage and Chat codec."""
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
files = Path(sys.argv[2]).resolve()
output = Path(sys.argv[3])
verify_normalization = '--normalized' in sys.argv[4:]
animation_only = '--animation' in sys.argv[4:]
P, S = C.c_void_p, C.c_char_p
for name, args, result in (
    ('dc_open', [S], P), ('dc_close', [P], None), ('dc_free', [P], None),
    ('dc_add_chat', [P, S, S, S], C.c_int), ('dc_run', [P, S, S, S, P], P),
    ('dc_messages', [P, S], P),
):
    function = getattr(sdk, name)
    function.argtypes, function.restype = args, result

runs = {}
errors = []
seen = ('plain', 'sample.jpg', 'sample.webp', 'sample.gif', 'oversized.png',
        'corrupt.png', 'mislabeled.jpg', 'text-only')
formats = {
    'sample.jpg': ('image/jpeg', 2, 1),
    'sample.webp': ('image/webp', 2, 1),
    'sample.gif': ('image/gif', 2, 1),
    'oversized.png': ('image/png', 2400, 2100),
}
if verify_normalization:
    formats.update({'rotated.jpg': ('image/jpeg', 2, 1), 'animated.gif': ('image/gif', 2, 1),
                    'noisy.png': ('image/png', 1024, 1024)})
    seen += ('rotated.jpg', 'animated.gif', 'noisy.png', 'too-wide.png', 'too-many-bytes.png',
             'broken.jpg', 'broken.webp', 'broken.gif')
if animation_only:
    formats = {
        'animated.webp': ('image/webp', 2, 1),
        'offset.webp': ('image/webp', 4, 1),
        'animated.png': ('image/png', 2, 1),
        'fallback.png': ('image/png', 2, 1),
        'fallback.apng': ('image/png', 2, 1),
    }
    seen = tuple(formats) + ('malformed-animation.png', 'malformed-animation.webp')


class Peer(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        try:
            request = json.loads(self.rfile.read(int(self.headers['Content-Length'])))
            name = next(row['content'] for row in request['messages']
                        if row['role'] == 'user' and isinstance(row['content'], str))
            assert name in seen
            history = runs.setdefault(name, [])
            history.append(request)
            available = {row['function']['name'] for row in request.get('tools', [])}
            assert ('read_image' in available) == (name != 'text-only')
            call = len(history) == 1 and name != 'text-only'
            message = dict(role='assistant', content=None if call else 'Image fixture settled')
            if call:
                message['tool_calls'] = [dict(type='function', id='owned-read-image', function=dict(
                    name='read_image', arguments=json.dumps(dict(file_path=name))))]
            body = json.dumps(dict(choices=[dict(index=0, message=message,
                finish_reason='tool_calls' if call else 'stop')])).encode()
            self.send_response(200)
            self.send_header('Content-Type', 'application/json')
            self.send_header('Content-Length', str(len(body)))
            self.end_headers()
            self.wfile.write(body)
        except Exception as error:
            errors.append(repr(error))
            self.send_error(500)


class Server(socketserver.ThreadingMixIn, http.server.HTTPServer):
    daemon_threads = True


def take(raw):
    assert raw
    try:
        return json.loads(C.string_at(raw))
    finally:
        sdk.dc_free(raw)

def pixel(source, x=0, alpha=False):
    """A first-row pixel in a noninterlaced, native 8-bit RGB/RGBA PNG."""
    offset, parts = 8, []
    while offset < len(source):
        length, kind = struct.unpack_from('>I4s', source, offset)
        body = source[offset+8:offset+8+length]
        if kind == b'IHDR':
            _, _, depth, color, _, _, interlaced = struct.unpack('>IIBBBBB', body)
            assert depth == 8 and color in (2, 6) and interlaced == 0
        if kind == b'IDAT':
            parts.append(body)
        offset += 12 + length
    scan = zlib.decompress(b''.join(parts))
    assert scan[0] <= 4
    channels = 4 if color == 6 else 3
    row = bytearray(scan[1:1+(x+1)*channels])
    # The preceding row is zero, so Sub and Paeth add the left predictor.
    for i in range(channels, len(row)):
        predictor = row[i-channels]
        if scan[0] in (1, 4):
            row[i] = (row[i]+predictor) & 255
        elif scan[0] == 3:
            row[i] = (row[i]+predictor//2) & 255
    rgba = tuple(row[x*channels:]) + ((255,) if channels == 3 else ())
    return rgba if alpha else rgba[:3]

def projected(request):
    return [part['image_url']['url'] for message in request['messages']
            if isinstance(message.get('content'), list)
            for part in message['content'] if part['type'] == 'image_url']


records = []
replays = []
with tempfile.TemporaryDirectory(prefix='dunlin-project-format-') as temp, Server(('127.0.0.1', 0), Peer) as server:
    state, work = Path(temp)/'state', Path(temp)/'work'
    state.mkdir(mode=0o700)
    work.mkdir(mode=0o700)
    for file in files.iterdir():
        (work/file.name).write_bytes(file.read_bytes())
    worker = threading.Thread(target=server.serve_forever, daemon=True)
    worker.start()
    db = sdk.dc_open(os.fsencode(state))
    assert db
    try:
        for index, name in enumerate(seen):
            chat = ('fixture-' + str(index)).encode()
            assert sdk.dc_add_chat(db, chat, chat, os.fsencode(work))
            config = dict(base_url='http://127.0.0.1:{}/v1'.format(server.server_port), model='owned',
                          protocol='chat', stream=False, desktop_tools='readOnly',
                          desktop_input_modalities=['text'] if name == 'text-only' else ['text','image'])
            result = take(sdk.dc_run(db, chat, json.dumps(config).encode(), name.encode(), None))
            assert result['status'] == 'completed' and not errors, (name, result, errors)
            assert len(runs[name]) == (1 if name == 'text-only' else 2), name
            observed = projected(runs[name][-1])
            messages = take(sdk.dc_messages(db, chat))
            stored = [row['attachment'] for row in messages if row.get('attachment')]
            assert len(observed) == len(stored) <= 1, name
            record = dict(id=name, accepted=bool(stored))
            if stored:
                prefix, data = observed[0].split(',', 1)
                assert prefix == 'data:image/png;base64'
                pixels = base64.b64decode(data, validate=True)
                digest = hashlib.sha256(pixels).hexdigest()
                meta = stored[0]
                assert meta['sha256'] == digest
                record.update(width=meta['width'], height=meta['height'], mime='image/png', sha256=digest)
            if verify_normalization:
                assert bool(stored) == (name == 'plain' or name in formats), (name, record)
                if name in formats:
                    mime, width, height = formats[name]
                    original = (work/name).read_bytes()
                    provenance = next(json.loads(message['content'])['sourceImage']
                                      for message in runs[name][-1]['messages'] if message['role'] == 'tool')
                    assert provenance == dict(mime=mime, width=width, height=height, bytes=len(original),
                                              sha256=hashlib.sha256(original).hexdigest()), (name, provenance)
                    record['sourceImage'] = provenance
                    assert len(pixels) <= 1048576 and max(meta['width'], meta['height']) <= 1024
                    if name == 'oversized.png':
                        assert meta['width'] >= 768 and abs(meta['width'] * height - meta['height'] * width) <= width
                    elif name == 'noisy.png':
                        assert len(original) > 1048576 and 1 <= meta['width'] == meta['height'] < 1024
                    elif name == 'rotated.jpg':
                        assert (meta['width'], meta['height']) == (height, width)
                    else:
                        assert (meta['width'], meta['height']) == (width, height)
                    if mime != 'image/jpeg' and name != 'noisy.png':
                        first = pixel(pixels, 2 if name == 'offset.webp' else 0)
                        assert all(abs(a-b) <= 1 for a,b in zip(first,(22,42,99))), (name, first)
                        if name == 'offset.webp':
                            assert pixel(pixels, alpha=True) == (0,0,0,0)
                        if animation_only:
                            record['framePixel'] = list(first)
                    else:
                        assert any(pixel(pixels)), name
                    replays.append((chat, name, config, observed))
            records.append(record)
        if verify_normalization:
            sdk.dc_close(db)
            db = sdk.dc_open(os.fsencode(state))
            assert db
            for chat, name, config, observed in replays:
                (work/name).unlink()
                resumed = take(sdk.dc_run(db, chat, json.dumps(config).encode(), b'Observe retained pixels', None))
                assert resumed['status'] == 'completed' and projected(runs[name][-1]) == observed, (name, resumed)
    finally:
        sdk.dc_close(db)
        server.shutdown()
        worker.join()
output.write_text(''.join(json.dumps(row, ensure_ascii=False) + '\n' for row in records), encoding='utf-8')
print('Observed exact project image format acceptance and retained pixel provenance for {} cases'.format(len(records)))
