#!/usr/bin/env python3
"""Actual private desktop preview/final binding regression; scripted loopback
HTTP only, no App/account/vault/real model. SDK must be owner-frozen already.
Caller supplies a fresh owned child; existing fixture retains exact observations.
"""
import argparse
import ctypes as C
import json
from pathlib import Path
from desktop_budget_preview import Fixture, encode, require, sha


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('sdk', type=Path)
    p.add_argument('--stage', type=Path, required=True)
    p.add_argument('--sdk-ready', action='store_true')
    args = p.parse_args()
    require(args.sdk_ready and (args.stage / 'OWNER').is_file(), 'owned stage and SDK ready required')
    f = Fixture(args.sdk.resolve(strict=True), args.stage.resolve(strict=True))
    print('OWNED_RUN_ROOT=' + str(f.root), flush=True)
    try:
        # The legacy preview fixture intentionally overrides native stream=False
        # although registry preview uses Runtime's default stream=True. Retain
        # the first mismatch as evidence; this route uses identical settings and
        # a real scripted SSE peer rather than comparing different envelopes.
        class StreamPeer(f.server.RequestHandlerClass):
            def do_POST(self):
                raw = self.rfile.read(int(self.headers['Content-Length']))
                f.seen.append(dict(method='POST', path=self.path, raw=raw.decode(),
                                   authorization=self.headers.get('Authorization')))
                f.write('stream-http-%03d.json' % len(f.seen), json.loads(raw))
                response = b'data: ' + encode(dict(choices=[dict(index=0,
                    delta=dict(role='assistant', content='PREVIEW-FIXTURE-OK'), finish_reason=None)]))
                response += b'\n\ndata: ' + encode(dict(choices=[dict(index=0, delta={}, finish_reason='stop')]))
                response += b'\n\ndata: [DONE]\n\n'
                self.send_response(200)
                self.send_header('Content-Type', 'text/event-stream')
                self.send_header('Content-Length', str(len(response)))
                self.end_headers()
                self.wfile.write(response)
        f.server.RequestHandlerClass = StreamPeer
        text = 'Same actual request: 中文 and source authority.'
        before = f.preview(text=text)
        target = before['targetView']
        require(target['measure'] == 'conditional-target-estimate', target)
        require(target['marginTokens'] == f.policy['reserve'] and not target['lowerBoundOnly'], target)
        n = len(f.seen)
        def execute(chat, text, policy):
            config = f.ok('config.model', id='fixture', revision=f.registry['revision'])
            config.update(stream=True, desktop_context=policy, desktop_project_context=[], desktop_tools='noTools')
            config['max_tokens'] = policy['requestedOutput']
            committed = C.c_int(-1)
            result = f.value(f.lib.dc_run_message_with_secret(f.store, chat.encode(), encode(config),
                text.encode(), C.byref(f.hooks), b'', None, C.byref(committed)))
            return result, committed
        result, committed = execute('fresh', text, f.policy)
        require(result['status'] == 'completed' and committed.value == 1 and len(f.seen) == n + 1, result)
        f.lib.dc_read_view.argtypes, f.lib.dc_read_view.restype = [C.c_char_p, C.c_char_p], C.c_void_p
        def read(op, **fields):
            out = f.value(f.lib.dc_read_view(str(f.data).encode(), encode(dict(op=op, **fields))))
            require(out['ok'], out)
            return out['data']
        segment = read('trace.segments', chat='fresh')['items'][0]
        events = read('trace.events', chat='fresh', segment=segment['id'], kind='context.target.final')['items']
        require(len(events) == 1, events)
        final = events[0]['body']
        require(final['boundaryStatus'] == 0 and final['measure'] == 'conditional-target-estimate', final)
        require(final['fullEnvelope'] == target['fullEnvelope'] and
                final['protectedEnvelope'] == target['protectedEnvelope'], target, final)
        require(final['target'] == target['target'] and final['capabilities'] == target['capabilities'], target, final)
        require(final['fullInput'] == target['fullInput'] and final['protectedInput'] == target['protectedInput'], target, final)
        require(not f.approvals and not f.errors and not f.seen[-1]['authorization'], f.approvals, f.errors)
        f.write('target-view-binding.json', dict(preview=before, final=final,
            finalHTTPBodySHA256=sha(f.seen[-1]['raw'].encode()), finalOutcome=result,
            scope='Actual desktop/SQLite/projectors/serializer/final guard, scripted loopback response, not native App/real-model acceptance'))
        print('PASS actual desktop preview/final same full+protected envelope/input identities; explicit estimate+margin; one loopback dispatch/no approval/auth')
        f.chat('recent')
        old_text = 'OLDER SOURCE CONTENT. ' * 1000
        f.seed('recent', messages=[dict(role='user', content=old_text), dict(role='assistant', content='old answer')])
        recent_policy = dict(f.policy, threshold=.25)
        recent = f.preview(chat='recent', text=text, policy=recent_policy)['targetView']
        n = len(f.seen)
        result, committed = execute('recent', text, recent_policy)
        require(result['status'] == 'completed' and committed.value == 1 and len(f.seen) == n + 1, result)
        segment = read('trace.segments', chat='recent')['items'][0]
        finals = read('trace.events', chat='recent', segment=segment['id'], kind='context.target.final')['items']
        require(len(finals) == 1, finals)
        selected = finals[0]['body']
        require(selected['boundaryStatus'] == 0 and selected['measure'] == 'conditional-target-estimate', selected)
        require(recent['fullEnvelope'] != selected['fullEnvelope'], recent, selected)
        require(recent['protectedEnvelope'] == selected['fullEnvelope'] == selected['protectedEnvelope'], recent, selected)
        require(old_text not in f.seen[-1]['raw'], 'recent wire retained excluded prefix')
        f.write('recent-selected-mapping.json', dict(previewFull=recent, actualSelected=selected,
            finalHTTPBodySHA256=sha(f.seen[-1]['raw'].encode()), outcome=result,
            mapping='Preview original full differs from actual selected full; production protected candidate matches dispatched selected envelope'))
        print('PASS actual recent compaction maps preview original-full to dispatched selected protected candidate; no false full-byte equality')
    finally:
        f.close()


if __name__ == '__main__':
    main()
