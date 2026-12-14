#!/usr/bin/env python3
"""Actual macOS CLI + timed loopback HTTP peer; NOT real-provider evidence.

No model credentials, tool approval, user data or remote SSH. Default durations
exercise the production 60s/120s timers and a stream over 120s without shortcuts.
"""
import argparse
from concurrent.futures import ThreadPoolExecutor
import hashlib
import http.server
import json
import os
from pathlib import Path
import signal
import subprocess
import sys
import threading
import time


def main():
    ap = argparse.ArgumentParser(__doc__)
    ap.add_argument('--binary', required=True, type=Path)
    ap.add_argument('--output', required=True, type=Path)
    ap.add_argument('--report', required=True, type=Path)
    args = ap.parse_args()
    assert sys.platform == 'darwin'
    binary, out = args.binary.resolve(), args.output.resolve()
    out.mkdir(mode=0o700, parents=True, exist_ok=False)
    report = args.report.resolve(); report.parent.mkdir(parents=True, exist_ok=True)
    traces, errors, lock = [], [], threading.Lock()
    def trace(**fields):
        with lock: traces.append(dict(at=time.monotonic(), **fields))
    def chunk(content=None, finish=None):
        delta = dict(role='assistant', content=content) if content is not None else {}
        return b'data: ' + json.dumps(dict(choices=[dict(index=0, delta=delta, finish_reason=finish)])).encode() + b'\n\n'
    class Peer(http.server.BaseHTTPRequestHandler):
        def log_message(self, *_): pass
        def do_POST(self):
            case = 'unknown'
            try:
                body = json.loads(self.rfile.read(int(self.headers['Content-Length'])))
                assert not self.headers.get('Authorization')
                case = body['model']; trace(case=case, event='request')
                if case == 'first': time.sleep(65)
                if case == 'long': time.sleep(20)
                if case == 'cancel': time.sleep(5)
                self.send_response(200); self.send_header('Content-Type', 'text/event-stream'); self.end_headers()
                trace(case=case, event='headers')
                if case == 'idle':
                    self.wfile.write(chunk('OWNED_PARTIAL ')); self.wfile.flush()
                    trace(case=case, event='last_byte_before_stall'); time.sleep(125)
                elif case == 'long':
                    for i in range(64):
                        self.wfile.write(chunk('OWNED_%02d ' % i)); self.wfile.flush()
                        trace(case=case, event='chunk', index=i); time.sleep(2)
                elif case == 'hard':
                    for i in range(20):
                        self.wfile.write(chunk('OWNED_HEARTBEAT ')); self.wfile.flush(); time.sleep(.2)
                elif case == 'bytes': self.wfile.write(chunk('x' * 20000))
                self.wfile.write(chunk(finish='stop') + b'data: [DONE]\n\n'); self.wfile.flush()
                trace(case=case, event='complete')
            except (BrokenPipeError, ConnectionResetError): trace(case=case, event='client_closed')
            except BaseException as e:
                with lock: errors.append(dict(case=case, error=repr(e)))

    with http.server.ThreadingHTTPServer(('127.0.0.1', 0), Peer) as server:
        threading.Thread(target=server.serve_forever, daemon=True).start()
        def run(case):
            directory = out/case; directory.mkdir(); (directory/'work').mkdir(); (directory/'sessions').mkdir(mode=0o700)
            config = dict(base_url=f'http://127.0.0.1:{server.server_port}/v1', model=case, stream=True,
                          workspace=str(directory/'work'), session_dir=str(directory/'sessions'), max_rounds=2,
                          max_output_bytes=16384, max_response_bytes=4096 if case == 'bytes' else 262144)
            if case == 'hard': config['timeout_ms'] = 1500
            path = directory/'config.json'; path.write_text(json.dumps(config))
            command = [str(binary), '--config', str(path), '--json', 'run', 'Return the owned fixture response only.']
            env = dict(os.environ, NO_PROXY='127.0.0.1', no_proxy='127.0.0.1')
            started = time.monotonic(); process = subprocess.Popen(command, env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
            if case == 'cancel':
                deadline = time.monotonic()+5
                while time.monotonic()<deadline:
                    with lock: entered = any(x['case']==case and x['event']=='request' for x in traces)
                    if entered: break
                    time.sleep(.02)
                assert entered, 'owned cancel request did not start'
                process.send_signal(signal.SIGINT)
            try: stdout, stderr = process.communicate(timeout=180)
            except BaseException:
                process.kill(); process.communicate(); raise
            elapsed = time.monotonic()-started
            values = [json.loads(line) for line in stdout.splitlines()]
            value = values[-1]
            row = dict(case=case, command=command, exit=process.returncode, seconds=elapsed,
                       stdout=stdout, stderr=stderr, result=value,
                       configSHA256=hashlib.sha256(path.read_bytes()).hexdigest())
            if case == 'long': assert value['status']=='completed' and 'OWNED_63' in value['text'] and elapsed>=148, row
            elif case == 'first': assert value['status']=='timeout' and 'model_first_byte_timeout:' in value['text'] and 60<=elapsed<70, row
            elif case == 'idle': assert value['status']=='timeout' and 'model_idle_timeout:' in value['text'] and 120<=elapsed<130, row
            elif case == 'hard': assert value['status']=='timeout' and value['text']=='model request timed out' and elapsed<5, row
            elif case == 'cancel': assert value['status']=='cancelled' and elapsed<3, row
            elif case == 'bytes': assert value['status']=='budget', row
            row['pass'] = True
            return row
        rows = []
        try:
            with ThreadPoolExecutor(max_workers=6) as pool:
                futures = [(case, pool.submit(run, case)) for case in ['long','first','idle','hard','cancel','bytes']]
                for case, future in futures:
                    try: rows.append(future.result())
                    except BaseException as e: rows.append(dict(case=case, pass_=False, error=repr(e)))
        finally:
            server.shutdown()
            document = dict(results=rows, peer=traces, peerErrors=errors,
                            binarySHA256=hashlib.sha256(binary.read_bytes()).hexdigest(),
                            runnerSHA256=hashlib.sha256(Path(__file__).read_bytes()).hexdigest(),
                            scope='Actual macOS CLI and production transport/timers, deterministic loopback peer; not a real model/provider or native UI claim.')
            report.write_text(json.dumps(document, ensure_ascii=False, indent=2)+'\n')
        assert len(rows)==6 and all(row.get('pass') for row in rows) and not errors, rows
        print(json.dumps(dict(pass_=True, cases=6, report=str(report))))


if __name__ == '__main__': main()
