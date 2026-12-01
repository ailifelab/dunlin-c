"""Opt-in live OFM checks for the Desktop SDK text stream and final reply."""
import argparse
import ctypes as C
import os
from pathlib import Path
import tempfile
import time

from desktop_our_free_model import SDK, fixture_key, read, wire, wire_sdk
from desktop_our_free_model_live import KILO_MODELS, PUBLIC_MODELS, emit

Event = C.CFUNCTYPE(None, C.c_void_p, C.c_char_p, C.c_char_p)
Approve = C.CFUNCTYPE(C.c_int, C.c_void_p, C.c_char_p, C.c_char_p)
Cancelled = C.CFUNCTYPE(C.c_int, C.c_void_p)
DIAGNOSTICS = (
    'incomplete SSE stream', 'unsupported completion finish_reason', 'model stopped at its token limit',
    'model reported an error in stream', 'invalid provider token statistic', 'invalid model usage object',
    'expected one active streaming choice', 'data after [DONE]', 'invalid SSE payload',
    'No final response', 'no assistant content', 'deadline', 'timeout', 'HTTP 429', 'HTTP 502',
)
ANSWER = 'OFM_OK'
PROMPT = 'Reply with exactly: ' + ANSWER


class Hooks(C.Structure):
    _fields_ = [('user', C.c_void_p), ('event', Event),
                ('approve', Approve), ('cancelled', Cancelled)]


def poll(check, ready, seconds):
    deadline = time.monotonic() + seconds
    while True:
        result = check()
        if ready(result) or time.monotonic() >= deadline:
            return result
        time.sleep(0.5)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('sdk')
    parser.add_argument('settings', type=Path)
    parser.add_argument('scratch', type=Path)
    parser.add_argument('--base-url')
    parser.add_argument('--model', action='append', choices=PUBLIC_MODELS + KILO_MODELS, required=True)
    args = parser.parse_args()
    if not 2 <= len(args.model) <= 3 or len(set(args.model)) != len(args.model):
        parser.error('--model requires two or three distinct free models')

    sdk = SDK(args.sdk)
    wire_sdk(sdk)
    override = args.base_url.encode() if args.base_url else None
    status, endpoint, secret = poll(lambda: read(sdk, args.settings, override),
                                    lambda value: value[0] == 0, 20)
    emit(check='settings', import_status=status)
    if status != 0:
        return 1
    route = dict(base_url=endpoint.decode(), protocol='chat', desktop_auth='bearer')

    def list_models(key):
        return sdk.take(sdk.lib.dc_list_models(wire(route), key, None))

    invalid_key = fixture_key().encode()
    invalid = poll(lambda: list_models(invalid_key), lambda value: value.get('httpStatus'), 15)
    emit(check='invalid_bearer', http_status=invalid.get('httpStatus'))
    if invalid.get('ok') or invalid.get('httpStatus') != 401:
        return 1

    def listed_ids(value):
        return {row['id'] for row in value.get('models', [])}

    catalog = poll(lambda: list_models(secret),
                   lambda value: set(args.model).issubset(listed_ids(value)), 45)
    selected = [model for model in args.model if model in listed_ids(catalog)]
    emit(check='catalog', http_status=catalog.get('httpStatus'), requested_models_found=selected)
    if not catalog.get('ok') or len(selected) < 2:
        return 1

    with tempfile.TemporaryDirectory(prefix='ofm-stream-', dir=args.scratch) as tmp:
        root = Path(tmp)
        work = root / 'work'
        work.mkdir(mode=0o700)
        db = sdk.lib.dc_open(os.fsencode(root))
        if not db:
            emit(check='desktop_state', opened=False)
            return 1
        try:
            successes = 0
            for index, model in enumerate(selected):
                chat = f'ofm-stream-{index}'.encode()
                if not sdk.lib.dc_add_chat(db, chat, model.encode(), os.fsencode(work)):
                    emit(check='desktop_chat', model=model, opened=False)
                    return 1
                deltas = []

                @Event
                def event(_user, name, text):
                    if name == b'delta' and text:
                        deltas.append(text)

                hooks = Hooks(None, event, Approve(), Cancelled())
                config = wire(dict(route, model=model, stream=True,
                                   desktop_tools='noTools', task_timeout_ms=40000))
                result = sdk.take(sdk.lib.dc_run_with_secret(
                    db, chat, config, PROMPT.encode(), C.byref(hooks), secret))
                completed = result.get('status') == 'completed'
                final_matches = (result.get('text') or '').strip() == ANSWER
                stream_matches = b''.join(deltas).decode(errors='replace').strip() == ANSWER
                emit(check='streaming_completion', model=model, completed=completed,
                     delta_events=len(deltas), stream_matches=stream_matches, final_matches=final_matches,
                     status=result.get('status'),
                     diagnostic=next((message for message in DIAGNOSTICS
                                      if message.lower() in (result.get('text') or '').lower()), None))
                successes += completed and final_matches and stream_matches
                if successes == 2:
                    return 0
        finally:
            sdk.lib.dc_close(db)
    return 1


if __name__ == '__main__':
    raise SystemExit(main())
