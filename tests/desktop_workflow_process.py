"""Run the fixed Workflow guest under the native policy and C worker transport."""
import ctypes as C
import json
import os
from pathlib import Path
import select
import shutil
import signal
import socket
import subprocess
import sys
import tempfile
import time


lib = C.CDLL(sys.argv[1])
node = Path(sys.argv[2]).resolve()
options = sys.argv[3:]
compat_home = Path(options[1]).resolve() if options[:1] == ["--compat-cache"] else None
project = Path(__file__).resolve().parents[1]
P, S = C.c_void_p, C.c_char_p
Cancelled = C.CFUNCTYPE(C.c_int, P)
Callback = C.CFUNCTYPE(P, P, S, P)


class Hooks(C.Structure):
    _fields_ = [("user", P), ("event", P), ("approve", P), ("cancelled", Cancelled)]


for name, arguments, result in [
    ("dc_workflow_worker_open", [S, S, S, C.c_uint, P, C.POINTER(P)], P),
    ("dc_worker_call_native", [P, S, S, P, Callback, P], P),
    ("dc_worker_close", [P], None), ("dc_worker_alive", [P], C.c_int),
]:
    entry = getattr(lib, name)
    entry.argtypes, entry.restype = arguments, result
if compat_home:
    lib.dc_dsh_workflow_worker_open.argtypes = [S, S, S, S, C.c_uint, P, C.POINTER(P)]
    lib.dc_dsh_workflow_worker_open.restype = P
allocator = C.CDLL(None)
allocator.free.argtypes, allocator.free.restype = [P], None
allocator.strdup.argtypes, allocator.strdup.restype = [S], P


def read(raw):
    assert raw
    try:
        return json.loads(C.string_at(raw))
    finally:
        allocator.free(raw)


def encode(value):
    return json.dumps(value).encode()


def initialize(body):
    return dict(body=body, meta={"name": "owned", "description": "Owner fixture"},
                args={}, limits=dict(maxConcurrentAgents=2, maxTotalAgents=4,
                                     maxItemsPerCall=4, syncTimeoutMs=1000))


def open_worker(assets, home, timeout=4000, cache=compat_home):
    error = P()
    paths = (os.fsencode(node), os.fsencode(assets), os.fsencode(home))
    if cache:
        worker = lib.dc_dsh_workflow_worker_open(*paths, os.fsencode(cache), timeout, None, C.byref(error))
    else:
        worker = lib.dc_workflow_worker_open(*paths, timeout, None, C.byref(error))
    if not error:
        return worker, None
    try:
        return worker, C.string_at(error).decode()
    finally:
        allocator.free(error)


def active_children():
    listing = subprocess.check_output(["ps", "-ax", "-o", "pid=", "-o", "ppid=", "-o", "comm="],
                                      universal_newlines=True)
    return {int(pid): program for pid, parent, program in (line.split(maxsplit=2) for line in listing.splitlines())
            if int(parent) == os.getpid() and Path(program).name != "ps"}


with tempfile.TemporaryDirectory(prefix="dunlin-workflow-process-") as temporary:
    root = Path(temporary)
    home, assets = root / "home", root / 'assets "fixture"'
    home.mkdir(mode=0o700)
    host = assets / "hosts" / "node-dsh"
    vendor = assets / "compat" / "dsh" / "vendor"
    host.mkdir(parents=True)
    vendor.mkdir(parents=True)
    for copied in ("workflow-worker.mjs", "workflow-runtime.mjs", "native_bridge.mjs"):
        shutil.copyfile(project / "hosts" / "node-dsh" / copied, host / copied)
    shutil.copytree(project / "compat" / "dsh" / "vendor" / "workflow", vendor / "workflow")
    assert open_worker(assets, host)[1] == "invalid_workflow_worker_roots"
    assert open_worker(assets, home, 0)[1] == "invalid_workflow_worker_roots"
    if options == ["--expect-refusal"]:
        worker, error = open_worker(assets, home)
        if worker:
            lib.dc_worker_close(worker)
        assert not worker and error, error
        print("PASS unavailable namespace refuses to launch a Workflow process")
        raise SystemExit(0)
    if compat_home:
        missing = root / "missing-cache"
        missing.mkdir(mode=0o700)
        assert open_worker(assets, home, cache=missing)[1] == "engine_download_required"
        invalid = root / "bad-cache"
        shutil.copytree(compat_home, invalid)
        pinned = next(invalid.glob("glibc-*"))
        with (pinned / "COPYRIGHT").open("a") as bad:
            bad.write("owned fixture mismatch")
        assert open_worker(assets, home, cache=invalid)[1] == "engine_private_runtime_invalid"
        print("PASS Bionic Workflow rejects missing or modified private runtime before launch", flush=True)
    frame = initialize("phase('collect'); return await parallel([() => agent('one'), () => agent('two')])")
    callbacks, errors, pending = [], [], {}
    starts, disposed = [], []

    @Callback
    def owner(_, payload, _hooks):
        try:
            frame = json.loads(payload)
            name = frame["method"]
            args = frame["arguments"]
            callbacks.append(name)
            if name == "workflow.startChild":
                starts.append(args["prompt"])
                ident = len(starts)
                pending[ident] = args["prompt"]
                data = dict(callId=ident, childId="fixture-" + str(ident))
            elif name == "workflow.childResult":
                data = dict(stopReason="completed", output=[dict(type="text", text=pending[args["callId"]])])
            elif name == "workflow.disposeChild":
                disposed.append(args["callId"])
                pending.pop(args["callId"])
                data = None
            elif name == "workflow.progress":
                assert isinstance(args["events"], list)
                data = None
            else:
                raise AssertionError(name)
            return allocator.strdup(encode(dict(ok=True, data=data)))
        except BaseException as error:
            errors.append(repr(error))
            return allocator.strdup(b'{"ok":false}')

    def call(worker, frame, hooks=None):
        return read(lib.dc_worker_call_native(worker, b"workflow.run", encode(frame), hooks, owner, None))

    prior = active_children()
    worker, error = open_worker(assets, home)
    assert worker, error
    try:
        assert len(active_children().keys() - prior.keys()) == 1
        rejected = call(worker, initialize(None))
        assert not rejected["ok"] and not callbacks
        result = call(worker, frame)
        assert result["ok"] and result["data"]["stopReason"] == "completed", result
        assert result["data"]["value"] == ["one", "two"] and starts == ["one", "two"], result
        assert sorted(disposed) == [1, 2] and not pending and not errors
        assert callbacks.index("workflow.childResult") > max(i for i, n in enumerate(callbacks)
                                                            if n == "workflow.startChild")
        before = list(callbacks)
        assert call(worker, frame)["error"] == "worker_method_error"
        assert callbacks == before
    finally:
        lib.dc_worker_close(worker)
    after = active_children()
    assert after == prior, (prior, after)
    print("PASS fixed Workflow process and owned C callback transport, one run, ordered results and disposal", flush=True)

    for mode in ("cancelled", "timeout"):
        worker, error = open_worker(assets, home, 1200)
        assert worker, error
        try:
            pids = active_children().keys() - prior.keys()
            assert len(pids) == 1
            cancel_at = time.monotonic() + .35

            @Cancelled
            def stop(_):
                return mode == "cancelled" and time.monotonic() >= cancel_at

            hooks = Hooks(None, None, None, stop)
            # The VM's initial timeout does not own the asynchronous continuation.
            hang = initialize("await Promise.resolve(); while (true) {}")
            outcome = call(worker, hang, C.byref(hooks))
            assert outcome == dict(ok=False, error=mode, effectState="unknown"), outcome
            assert not lib.dc_worker_alive(worker) and active_children() == prior
            assert call(worker, hang)["error"] == "worker_unavailable"
        finally:
            lib.dc_worker_close(worker)
    print("PASS owner cancellation and timeout reap the process, retain unknown and refuse replay", flush=True)

    # A trusted fixture entry probes the actual kernel policy directly, outside
    # the Workflow VM. The production entry above always runs unmodified.
    outside = root / "outside.txt"
    outside.write_text("isolated external fixture")
    before = outside.read_bytes()
    probe = root / "probe" / "hosts" / "node-dsh"
    probe.mkdir(parents=True)
    with socket.socket() as server:
        server.bind(("127.0.0.1", 0))
        server.listen(1)
        with outside.open("rb") as sentinel:
            os.dup2(sentinel.fileno(), 77, inheritable=True)
            try:
                probe.joinpath("workflow-worker.mjs").write_text(r"""
import fs from 'node:fs'
import net from 'node:net'
import v8 from 'node:v8'
import { spawnSync } from 'node:child_process'
import { createInterface } from 'node:readline'
const absolute = OUTSIDE
const port = PORT
const privateRuntime = PRIVATE_RUNTIME
const write = value => process.stdout.write(JSON.stringify(value) + '\n')
const blocked = fn => { try { fn(); return false } catch (error) {
  const failures = process.platform === 'linux' ? ['EPERM', 'EACCES', 'ENOENT', 'EROFS'] : ['EPERM', 'EACCES']
  return failures.includes(error.code)
} }
write({ protocol:'dunlin.worker', major:1, nonce:process.env.DUNLIN_WORKER_NONCE, methods:['workflow.run'],
  runtime:{kind:'node-dsh-workflow.v1', node:process.versions.node} })
for await (const line of createInterface({input:process.stdin})) {
  const id = JSON.parse(line).id
  const path = process.env.HOME + '/allowed'
  fs.writeFileSync(path, 'inside')
  const network = await new Promise(resolve => {
    const socket = net.connect(port, '127.0.0.1')
    socket.on('error', error => resolve(error.code === 'EPERM' || error.code === 'EACCES'))
    socket.on('connect', () => { socket.destroy(); resolve(false) })
  })
  const child = spawnSync(process.platform === 'linux' ? '/workflow-node' : process.execPath,
    ['--version'], {encoding:'utf8'})
  let leaked = true
  try { fs.fstatSync(77) } catch (error) { leaked = error.code !== 'EBADF' }
  const result = {
    privateFile:fs.readFileSync(path, 'utf8') === 'inside',
    read:blocked(() => fs.readFileSync(absolute)),
    write:blocked(() => fs.writeFileSync(absolute, 'changed')),
    assets:blocked(() => fs.writeFileSync(new URL('./disallowed', import.meta.url), 'changed')),
    runtime: !privateRuntime || (fs.readFileSync('/workflow-runtime/COPYRIGHT', 'utf8').length > 0 &&
      blocked(() => fs.writeFileSync('/workflow-runtime/COPYRIGHT', 'changed'))),
    network,
    spawn:child.error?.code === 'EPERM' || child.error?.code === 'EACCES',
    leaked, heap:v8.getHeapStatistics().heap_size_limit,
  }
  write({jsonrpc:'2.0', id, result})
}
""".replace("OUTSIDE", json.dumps(str(outside))).replace("PORT", str(server.getsockname()[1]))
                    .replace("PRIVATE_RUNTIME", json.dumps(bool(compat_home))))
                worker, error = open_worker(probe.parents[1], home)
                assert worker, error
                try:
                    result = call(worker, frame)
                    assert result["ok"], result
                finally:
                    lib.dc_worker_close(worker)
                server.settimeout(.1)
                try:
                    connection, _ = server.accept()
                except socket.timeout:
                    pass
                else:
                    connection.close()
                    raise AssertionError("sandboxed peer reached the loopback listener")
            finally:
                os.close(77)
    limits = result["data"]
    assert 0 < limits.pop("heap") <= 128 * 1024**2
    assert limits == dict(privateFile=True, read=True, write=True, assets=True, runtime=True, network=True,
                          spawn=True, leaked=False), limits
    assert outside.read_bytes() == before
    assert (home / "allowed").exists() == (sys.platform == "darwin")
    assert active_children() == prior

    entry = probe / "workflow-worker.mjs"
    entry.write_text(entry.read_text().replace("node:process.versions.node", "node:'0.0.0'"))
    assert open_worker(probe.parents[1], home)[1] == "workflow_worker_handshake_mismatch"
    assert active_children() == prior
    print("PASS kernel denies outside/asset writes, outside reads, loopback, process launch and FD inheritance")

    if sys.platform == "linux":
        # Adopt the supervisor when its isolated C owner is killed.
        assert allocator.prctl(36, 1, 0, 0, 0) == 0  # PR_SET_CHILD_SUBREAPER
        receive, ready = os.pipe()
        owner_pid = os.fork()
        if owner_pid == 0:
            os.close(receive)
            worker, error = open_worker(assets, home, 5000)
            if not worker:
                os._exit(2)

            @Callback
            def acknowledge(_, request, _hooks):
                event = json.loads(request)
                if event["method"] != "workflow.progress":
                    return allocator.strdup(b'{"ok":false}')
                os.write(ready, b"running")
                return allocator.strdup(b'{"ok":true,"data":null}')

            script = initialize("log('running'); await Promise.resolve(); while (true) {}")
            lib.dc_worker_call_native(worker, b"workflow.run", encode(script), None, acknowledge, None)
            lib.dc_worker_close(worker)
            os._exit(3)
        os.close(ready)
        try:
            assert select.select([receive], [], [], 4)[0] and os.read(receive, 7) == b"running"
        finally:
            os.close(receive)
            os.kill(owner_pid, signal.SIGKILL)
            _, status = os.waitpid(owner_pid, 0)
            assert os.WIFSIGNALED(status) and os.WTERMSIG(status) == signal.SIGKILL
        deadline = time.monotonic() + 3
        while True:
            try:
                os.waitpid(-1, os.WNOHANG)
            except ChildProcessError:
                break
            assert time.monotonic() < deadline, active_children()
            time.sleep(.01)
        assert active_children() == prior
        print("PASS Linux host SIGKILL propagates to the supervisor and it reaps the active namespace")
