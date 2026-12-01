#!/usr/bin/env python3
"""Exercise the macOS process confinement through the independent worker API."""
import ctypes as C
import json
import os
from pathlib import Path
import socket
import sys
import tempfile


P, S = C.c_void_p, C.c_char_p
sdk = C.CDLL(sys.argv[1])
allocator = C.CDLL(None)
allocator.free.argtypes = [P]
for name, arguments, result in (
    ("dc_ptc_worker_open_runtime", [S, S, S, S, C.c_uint, P, C.POINTER(P)], P),
    ("dc_worker_call", [P, S, S, P], P),
    ("dc_worker_close", [P], None),
):
    function = getattr(sdk, name)
    function.argtypes, function.restype = arguments, result

node = Path(sys.argv[2]).resolve()
fixture = """
import fs from 'node:fs';
import net from 'node:net';
import readline from 'node:readline';
import {spawnSync} from 'node:child_process';

const print = record => process.stdout.write(JSON.stringify(record) + '\\n');
print({protocol:'dunlin.worker',major:1,nonce:process.env.DUNLIN_WORKER_NONCE,
  runtime:{kind:'node-dsh-ptc.v1',node:process.versions.node},methods:['ptc.run']});
const read = path => {try {fs.readFileSync(path); return 'allowed';} catch (error) {return error.code;}};
for await (const line of readline.createInterface({input:process.stdin})) {
  const request = JSON.parse(line);
  const {files, port} = request.params;
  const connection = await new Promise(resolve => {
    const client = net.connect({host:'127.0.0.1',port});
    client.once('connect', () => {client.destroy(); resolve('allowed');});
    client.once('error', error => resolve(error.code));
  });
  print({jsonrpc:'2.0',id:request.id,result:{files:files.map(read), connection,
    process:spawnSync('/usr/bin/true', []).error?.code ?? 'allowed'}});
  break;
}
"""


with tempfile.TemporaryDirectory(prefix="dunlin-node-confinement-") as directory, socket.socket() as listener:
    root = Path(directory)
    home, assets = root / "home", root / "assets"
    home.mkdir(mode=0o700)
    worker_dir = assets / "hosts" / "node-dsh"
    worker_dir.mkdir(parents=True)
    (worker_dir / "ptc-worker.mjs").write_text(fixture)
    sentinel = root / "secret-fixture.txt"
    sentinel.write_text("outside the worker")
    listener.bind(("127.0.0.1", 0))
    listener.listen()
    denied_paths = [str(sentinel)]
    license_file = node.parent.parent / "LICENSE"
    if license_file.is_file():
        denied_paths.append(str(license_file))

    def open_worker(executable):
        error = P()
        worker = sdk.dc_ptc_worker_open_runtime(os.fsencode(executable), os.fsencode(assets),
            os.fsencode(home), None, 5000, None, C.byref(error))
        detail = C.string_at(error).decode() if error else None
        if error:
            allocator.free(error)
        return worker, detail

    worker, error = open_worker(node)
    assert worker, error
    try:
        assert not list(home.glob(".dunlin-sandbox.*"))
        args = json.dumps(dict(files=denied_paths, port=listener.getsockname()[1])).encode()
        raw = sdk.dc_worker_call(worker, b"ptc.run", args, None)
        assert raw
        try:
            response = json.loads(C.string_at(raw))
        finally:
            allocator.free(raw)
        assert response["ok"], response
        result = response["data"]
        assert len(result["files"]) == len(denied_paths)
        assert all(code in ("EACCES", "EPERM") for code in result["files"]), result
        assert result["connection"] in ("EACCES", "EPERM"), result
        assert result["process"] in ("EACCES", "EPERM"), result
    finally:
        sdk.dc_worker_close(worker)

    invalid = root / "not-mach-o"
    invalid.write_text("not an executable image")
    invalid.chmod(0o700)
    worker, error = open_worker(invalid)
    assert not worker and error == "workflow_node_libraries_unavailable", (worker, error)
    assert not list(home.glob(".dunlin-sandbox.*"))
    print("PASS confined Node launch, unrelated file/network/process denial, invalid Mach-O and policy cleanup")
