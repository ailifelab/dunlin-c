"""Check OFM-style Chat usage frames without relaxing stream termination."""
import argparse
from http.server import BaseHTTPRequestHandler
import json
import os
from pathlib import Path
import tempfile

from desktop_our_free_model import SDK, server, wire, wire_sdk

USAGE = dict(prompt_tokens=3, completion_tokens=2, total_tokens=5)
TEXT = dict(choices=[dict(index=0, delta=dict(content='owned reply'), finish_reason=None)])
FINISH = dict(choices=[dict(index=0, delta={}, finish_reason='stop')])
METER = dict(choices=[], usage=USAGE)
DONE = '[DONE]'


class Gateway(BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        request = json.loads(self.rfile.read(int(self.headers['Content-Length'])))
        if self.path != '/v1/chat/completions' or request.get('stream') is not True:
            self.send_error(400)
            return
        frames = [frame.encode() if isinstance(frame, str) else wire(frame)
                  for frame in self.server.frames]
        body = b''.join(b'data: ' + frame + b'\n\n' for frame in frames)
        self.send_response(200)
        self.send_header('Content-Type', 'text/event-stream')
        self.send_header('Content-Length', str(len(body)))
        self.end_headers()
        self.wfile.write(body)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('sdk')
    parser.add_argument('scratch', type=Path)
    args = parser.parse_args()
    sdk = SDK(args.sdk)
    wire_sdk(sdk)
    cases = (
        ('usage-before-finish', [TEXT, METER, FINISH, DONE], True),
        ('usage-after-finish', [TEXT, FINISH, METER, DONE], True),
        ('no-usage', [TEXT, FINISH, DONE], True),
        ('empty-choices-without-usage', [TEXT, dict(choices=[]), FINISH, DONE], False),
        ('null-usage', [TEXT, dict(choices=[], usage=None), FINISH, DONE], False),
        ('invalid-usage', [TEXT, dict(choices=[], usage=dict(total_tokens='five')), FINISH, DONE], False),
        ('missing-finish', [TEXT, METER, DONE], False),
        ('missing-done', [TEXT, METER, FINISH], False),
        ('data-after-done', [TEXT, METER, FINISH, DONE, METER], False),
        ('content-after-finish', [TEXT, METER, FINISH, TEXT, DONE], False),
        ('gateway-error', [TEXT, METER, dict(error=dict(message='owned error')), DONE], False),
    )
    with tempfile.TemporaryDirectory(prefix='ofm-usage-', dir=args.scratch) as tmp, server(Gateway) as peer:
        root = Path(tmp)
        work = root / 'work'
        work.mkdir(mode=0o700)
        db = sdk.lib.dc_open(os.fsencode(root))
        assert db
        config = wire(dict(base_url=f'http://127.0.0.1:{peer.server_port}/v1', protocol='chat',
                           model='owned', stream=True, desktop_auth='none', desktop_tools='noTools'))
        try:
            for name, frames, success in cases:
                peer.frames = frames
                assert sdk.lib.dc_add_chat(db, name.encode(), name.encode(), os.fsencode(work))
                result = sdk.take(sdk.lib.dc_run_with_secret(
                    db, name.encode(), config, b'owned prompt', None, b''))
                assert result.get('status') == ('completed' if success else 'failed'), (name, result)
                if success:
                    assert result.get('text') == 'owned reply', (name, result)
                print('PASS', name, flush=True)
        finally:
            sdk.lib.dc_close(db)


if __name__ == '__main__':
    main()
