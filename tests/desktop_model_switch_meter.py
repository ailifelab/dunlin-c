#!/usr/bin/env python3
"""Real C route review: token estimates, byte diagnostics, no provider calls."""
import ctypes as C
import json
import pathlib
import sys
import tempfile


library = C.CDLL(str(pathlib.Path(sys.argv[1]).resolve()))
pointer, string = C.c_void_p, C.c_char_p
for name, arguments, result in [
    ('dc_open', [string], pointer), ('dc_close', [pointer], None),
    ('dc_free', [pointer], None), ('dc_bind_identity', [pointer, string], C.c_int),
    ('dc_workspace_request', [pointer, string], pointer),
    ('dc_transcript_restore', [pointer, string, string, string], C.c_int),
    ('dc_messages', [pointer, string], pointer),
]:
    function = getattr(library, name)
    function.argtypes, function.restype = arguments, result


def encode(value):
    return json.dumps(value, ensure_ascii=False).encode()


def decode(address):
    assert address
    try:
        return json.loads(C.string_at(address))
    finally:
        library.dc_free(address)


with tempfile.TemporaryDirectory(prefix='dunlin-switch-meter-') as directory:
    root = pathlib.Path(directory)
    root.chmod(0o700)
    store = library.dc_open(str(root).encode())
    assert store and library.dc_bind_identity(store, b'meter-owner')
    try:
        def request(operation, **fields):
            response = decode(library.dc_workspace_request(
                store, encode(dict(op=operation, **fields))))
            assert response['ok'], response
            return response.get('data')

        target = dict(id='target', name='Owned small target',
                      endpoint='http://127.0.0.1:9/v1', model='owned-no-network',
                      protocolName='chat', authentication='none', maxOutput=128,
                      deploymentLimit=1024, contextBudget=1024, contextReserve=128)
        registry = request('config.save', revision=0, models=[target], providers=[])
        samples = [('chinese', '已确认原文' * 300), ('ascii', 'x' * 1500),
                   ('long-ascii', 'x' * 4500)]
        observations = {}
        for chat, content in samples:
            transcript = dict(title=chat, messages=[dict(role='user', content=content),
                                                   dict(role='assistant', content='OK')])
            assert library.dc_transcript_restore(store, chat.encode(), b'meter-owner', encode(transcript))
            before = decode(library.dc_messages(store, chat.encode()))
            plan = request('chats.model.preview', chat=chat, target='target',
                           revision=registry['revision'])
            observations[chat] = plan
            assert decode(library.dc_messages(store, chat.encode())) == before
        # Print the actual receipts before assertions to preserve the old failure.
        print(json.dumps(observations, ensure_ascii=False, indent=2), flush=True)
        chinese, ascii_text, long_text = (observations[key] for key in ('chinese', 'ascii', 'long-ascii'))
        assert chinese['inputBudget'] == 768
        assert chinese['estimateKind'] == 'portable-history-heuristic-tokens', chinese
        assert chinese['historyEstimateTokens'] == ascii_text['historyEstimateTokens']
        assert 0 < chinese['historyEstimateTokens'] < chinese['inputBudget'] < chinese['historyBytes']
        assert chinese['historyBytes'] > ascii_text['historyBytes']
        assert chinese['contextFit'] == ascii_text['contextFit'] == 'within_history_estimate'
        assert long_text['historyEstimateTokens'] >= long_text['inputBudget']
        assert long_text['contextFit'] == 'requires_compaction'
        assert 'historyEstimateBytes' not in chinese
        # Equality remains a refusal, matching the request admission boundary.
        tokens = chinese['historyEstimateTokens']
        for extra in (0, 1):
            window = tokens + target['maxOutput'] + target['contextReserve'] + extra
            changed = dict(target, deploymentLimit=window, contextBudget=window)
            registry = request('config.save', revision=registry['revision'], models=[changed], providers=[])
            boundary = request('chats.model.preview', chat='chinese', target='target',
                               revision=registry['revision'])
            assert boundary['historyEstimateTokens'] == tokens
            assert boundary['contextFit'] == ('requires_compaction' if extra == 0 else 'within_history_estimate')
        print('PASS same-unit heuristic token comparison, independent UTF-8 byte diagnostics, '
              'long history still requires compaction and strict equality boundary; '
              'no network, canonical history unchanged')
    finally:
        library.dc_close(store)
