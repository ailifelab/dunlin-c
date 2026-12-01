"""Exercise idle desktop bindings, the actual file adapter, and cross-process tool turns."""
import ctypes as C
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time


lib = C.CDLL(sys.argv[1])
pointer = C.c_void_p
string = C.c_char_p
call_type = C.CFUNCTYPE(C.c_int, pointer, string, pointer, pointer, C.c_size_t,
                        C.c_uint, C.POINTER(pointer))


class Service(C.Structure):
    _fields_ = [('ctx', pointer), ('schema', pointer), ('check', pointer), ('call', call_type)]


for name, args, result in [
        ('dc_open', [string], pointer), ('dc_open_agent_worker', [pointer], pointer),
        ('dc_close', [pointer], None), ('dc_free', [pointer], None),
        ('dc_workspace_request', [pointer, string], pointer),
        ('dc_project_tools_open', [C.POINTER(Service), string, string], C.c_int),
        ('dc_project_tools_close', [C.POINTER(Service)], None),
        ('json_tokener_parse', [string], pointer), ('json_object_put', [pointer], C.c_int)]:
    function = getattr(lib, name)
    function.argtypes = args
    function.restype = result


def request(db, op, **args):
    reply = lib.dc_workspace_request(db, json.dumps(dict(op=op, **args)).encode())
    assert reply
    try:
        value = json.loads(C.string_at(reply))
        assert value['ok'], value
    finally:
        lib.dc_free(reply)


def tool(root, name, **args):
    service = Service()
    assert lib.dc_project_tools_open(C.byref(service), os.fsencode(root), b'ask')
    data = lib.json_tokener_parse(json.dumps(args).encode())
    reply = pointer()
    try:
        status = service.call(service.ctx, name.encode(), data, None, 4096, 5000, C.byref(reply))
        return status, C.string_at(reply).decode()
    finally:
        lib.dc_free(reply)
        lib.json_object_put(data)
        lib.dc_project_tools_close(C.byref(service))


def identity(path):
    st = path.stat()
    return str(path.resolve(strict=True)), st.st_dev, st.st_ino, hashlib.sha256(path.read_bytes()).hexdigest()


with tempfile.TemporaryDirectory() as temporary:
    base = Path(temporary).resolve()
    state = base / 'state'
    state.mkdir(mode=0o700)
    parent = base / 'parent'
    child = parent / 'child'
    child.mkdir(parents=True)
    target = child / 'note'
    target.write_text('original')
    before = identity(target)
    db = lib.dc_open(os.fsencode(state))
    assert db

    def project(root):
        request(db, 'projects.create', id=root.name, name=root.name, path=str(root),
                instructions='', model='', policy='ask', context=[])

    project(parent)
    with subprocess.Popen([sys.argv[2], parent], stdin=subprocess.PIPE,
                          stdout=subprocess.PIPE, text=True) as running:
        assert running.stdout.readline().strip() == 'ready'
        running.stdin.write('touch started && sleep 1 && touch finished\n')
        running.stdin.flush()
        deadline = time.monotonic() + 5
        while not (parent / 'started').exists() and time.monotonic() < deadline:
            time.sleep(.01)
        assert (parent / 'started').exists() and not (parent / 'finished').exists()
        project(child)
        assert (parent / 'finished').is_file()
        assert json.loads(running.stdout.readline())['status'] == 0
        running.stdin.close()
        assert running.wait(timeout=5) == 0
    print('PASS opened nested project during running parent command; publication waited for completion')

    def protected():
        for name, change in [('write_file', dict(text='changed')),
                             ('patch_file', dict(old_text='original', new_text='changed'))]:
            status, message = tool(parent, name, path='child/note', expected_sha256=before[-1], **change)
            assert status == 3 and 'another workspace' in message, (status, message)
            assert identity(target) == before and not list(child.glob('.dunlin-*'))
        status, message = tool(parent, 'write_file', path='child/extra', expected_sha256='new', text='new')
        assert status == 3 and not (child / 'extra').exists(), (status, message)

    protected()
    with subprocess.Popen([sys.argv[2], parent], stdin=subprocess.PIPE,
                          stdout=subprocess.PIPE, text=True) as external:
        assert external.stdout.readline().strip() == 'ready'
        reply, _ = external.communicate("sh -c 'echo changed > child/note'\n", timeout=5)
        assert external.returncode == 0 and json.loads(reply)['status'] == 9, reply
        assert identity(target) == before
    print('PASS separate command process honored idle desktop binding;', *before)
    lib.dc_close(db)
    db = lib.dc_open(os.fsencode(state))
    assert db
    protected()
    worker = lib.dc_open_agent_worker(db)
    assert worker
    lib.dc_close(db)
    protected()
    for root in (parent, child):
        result = tool(root, 'write_file', path='own', expected_sha256='new', text=root.name)
        assert result[0] == 0 and (root / 'own').read_text() == root.name, result
    print('PASS idle child excluded for create, overwrite and patch; owner restart and surviving worker;', *before)
    request(worker, 'projects.remove', id=child.name, revision=1, mode='keep')
    result = tool(parent, 'write_file', path='child/note', text='after release', expected_sha256=before[-1])
    assert result[0] == 0 and target.read_text() == 'after release', result
    lib.dc_close(worker)
    print('PASS parent and child wrote own files; removing final child binding released its directory')
