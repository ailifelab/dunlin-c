"""Run one trusted Python lifecycle inside a disposable workspace guest."""
import hashlib
import json
import os
from pathlib import Path
import platform
import re
import secrets
import selectors
import signal
import subprocess
import sys
import tempfile
import time

INPUT_LIMIT = 128 * 1024
OUTPUT_LIMIT = 64 * 1024
TRIAL_SECONDS = 20
WORKER_METHODS = ("plugins.activate", "plugins.deactivate", "plugins.list")
WORKER_ASSET = "dunlin-python-worker.py"


class TrialError(Exception):
    def __init__(self, code):
        self.code = code


def wire(value):
    return json.dumps(value, ensure_ascii=False, separators=(",", ":"), allow_nan=False).encode()


def unique_object(pairs):
    value = {}
    for key, item in pairs:
        if key in value:
            raise ValueError("duplicate JSON key")
        value[key] = item
    return value


def read_request(path):
    with path.open("rb") as stream:
        raw = stream.read(INPUT_LIMIT + 1)
    if len(raw) > INPUT_LIMIT:
        raise TrialError(65)
    request = json.loads(raw, object_pairs_hook=unique_object)
    required = {"id", "entry", "config"}
    if not isinstance(request, dict) or not required <= request.keys() <= required | {"runtimeDigest"}:
        raise TrialError(65)
    runtime_digest = request.get("runtimeDigest")
    if "runtimeDigest" in request and (
        not isinstance(runtime_digest, str) or not re.fullmatch(r"[0-9a-f]{64}", runtime_digest)
    ):
        raise TrialError(65)
    target, relative = request["id"], request["entry"]
    if not isinstance(target, str) or not re.fullmatch(r"[0-9a-f]{64}", target):
        raise TrialError(65)
    if not isinstance(relative, str) or not isinstance(request["config"], dict):
        raise TrialError(65)
    if not relative or len(relative.encode()) > 4096 or any(
        part in ("", ".", "..") for part in relative.split("/")
    ):
        raise TrialError(65)
    package = (path.parent / "package").resolve(strict=True)
    entry = (package / relative).resolve(strict=True)
    if package != path.parent / "package" or package not in entry.parents or not entry.is_file():
        raise TrialError(65)
    return target, package, relative, request["config"], hashlib.sha256(raw).hexdigest(), runtime_digest


def run_worker(worker, home, nonce, packets, runtime_digest):
    with tempfile.TemporaryFile(dir=home) as request:
        for packet in packets:
            request.write(wire(packet) + b"\n")
        request.seek(0)
        environment = {"HOME": home, "TMPDIR": home, "PATH": "/usr/bin:/bin",
                       "DUNLIN_WORKER_NONCE": nonce}
        command = [sys.executable, "-I", "-B", "-u", "-X", "utf8"]
        if runtime_digest:
            command.append("-S")
        command.append(str(worker))
        if runtime_digest:
            command.extend(("--managed", runtime_digest))
        with subprocess.Popen(command,
                              cwd=home, env=environment, stdin=request, stdout=subprocess.PIPE,
                              stderr=subprocess.DEVNULL, start_new_session=True) as process:
            try:
                deadline = time.monotonic() + TRIAL_SECONDS
                data = bytearray()
                with selectors.DefaultSelector() as ready:
                    ready.register(process.stdout, selectors.EVENT_READ)
                    while True:
                        remaining = deadline - time.monotonic()
                        if remaining <= 0 or not ready.select(remaining):
                            raise TrialError(69)
                        chunk = os.read(process.stdout.fileno(), 4096)
                        if not chunk:
                            break
                        data.extend(chunk)
                        if len(data) > OUTPUT_LIMIT:
                            raise TrialError(68)
                remaining = deadline - time.monotonic()
                if remaining <= 0:
                    raise TrialError(69)
                if process.wait(timeout=remaining):
                    raise TrialError(68)
            except subprocess.TimeoutExpired as error:
                raise TrialError(69) from error
            finally:
                # The trial owns this session. Descendants may keep the pipe
                # open after its leader exits. Stop the entire owned group.
                if process.returncode is None:
                    try:
                        os.killpg(process.pid, signal.SIGKILL)
                    except ProcessLookupError:
                        pass
    if not data.endswith(b"\n"):
        raise TrialError(68)
    frames = data.splitlines()
    if len(frames) != 4:
        raise TrialError(68)
    try:
        return [json.loads(frame, object_pairs_hook=unique_object) for frame in frames]
    except (ValueError, UnicodeError) as error:
        raise TrialError(68) from error


def result(reply, index, failure):
    if not isinstance(reply, dict) or reply.get("jsonrpc") != "2.0":
        raise TrialError(68)
    if type(reply.get("id")) is not int or reply["id"] != index:
        raise TrialError(68)
    if set(reply) == {"jsonrpc", "id", "error"} and isinstance(reply["error"], dict):
        raise TrialError(failure)
    if set(reply) != {"jsonrpc", "id", "result"}:
        raise TrialError(68)
    return reply["result"]


def trial(request_path):
    worker = Path(__file__).resolve().with_name(WORKER_ASSET)
    target, package, entry, config, digest, runtime_digest = read_request(request_path)
    nonce = secrets.token_hex(32)
    values = ({"id": target, "root": str(package), "entry": entry, "config": config},
              {"id": target}, {})
    packets = [dict(jsonrpc="2.0", id=i, method=method, params=params)
               for i, (method, params) in enumerate(zip(WORKER_METHODS, values), start=1)]
    with tempfile.TemporaryDirectory(prefix="dunlin-python-trial-") as home:
        hello, activated, deactivated, remaining = run_worker(worker, home, nonce, packets, runtime_digest)
    version = platform.python_version()
    expected = {"kind": "python", "version": version, "resourceChannel": 0,
                "permissionModel": "trusted-full-host"}
    if runtime_digest:
        expected["managedRuntimeDigest"] = runtime_digest
    if not isinstance(hello, dict) or hello.get("protocol") != "dunlin.worker" or (
        type(hello.get("major")) is not int or hello["major"] != 1 or hello.get("nonce") != nonce
        or hello.get("runtime") != expected or not isinstance(hello.get("methods"), list)
        or not all(method in hello["methods"] for method in WORKER_METHODS)
    ):
        raise TrialError(68)
    if result(activated, 1, 66) != {"id": target, "state": "active"}:
        raise TrialError(68)
    if result(deactivated, 2, 67) != {"state": "inactive"}:
        raise TrialError(68)
    if result(remaining, 3, 68) != []:
        raise TrialError(68)
    receipt = {"version": 1, "target": target, "requestSHA256": digest,
               "python": version, "arch": platform.machine(), "state": "inactive"}
    if runtime_digest:
        receipt["runtimeDigest"] = runtime_digest
    return receipt


def main(arguments):
    if len(arguments) != 1:
        return 65
    try:
        request = Path(arguments[0]).resolve(strict=True)
        receipt = trial(request)
    except TrialError as error:
        return error.code
    except (OSError, ValueError, UnicodeError, RecursionError):
        return 65
    sys.stdout.buffer.write(wire(receipt) + b"\n")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
